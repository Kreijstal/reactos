/* SPDX-License-Identifier: GPL-2.0-or-later
 * Headless console host. CSRSS owns the console, including line editing
 * and control dispatch. Only this process speaks VT on the external pipes.
 */
#include <windows.h>
#include <winioctl.h>
#include <drivers/condrv/pty.h>
#include <stdlib.h>
#include <stdio.h>
#include <wchar.h>

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#ifndef ENABLE_VIRTUAL_TERMINAL_INPUT
#define ENABLE_VIRTUAL_TERMINAL_INPUT 0x0200
#endif

static HANDLE Input, Output, ConsoleIn, ConsoleOut, FinishOutput;
static CRITICAL_SECTION ScreenLock;
static LONG Generation;
static LONG InheritCursor;

static BOOL
ReadExact(HANDLE File, void *Buffer, DWORD Size)
{
    BYTE *Ptr = Buffer;
    DWORD Bytes;
    while (Size)
    {
        if (!ReadFile(File, Ptr, Size, &Bytes, NULL) || !Bytes) return FALSE;
        Size -= Bytes;
        Ptr += Bytes;
    }
    return TRUE;
}

static BOOL
WriteAll(const char *Buffer, DWORD Size)
{
    DWORD Written;
    while (Size)
    {
        if (!WriteFile(Output, Buffer, Size, &Written, NULL) || !Written) return FALSE;
        Size -= Written;
        Buffer += Written;
    }
    return TRUE;
}

static BOOL
Resize(COORD Size)
{
    CONSOLE_SCREEN_BUFFER_INFO Info;
    SMALL_RECT Rect = {0, 0, Size.X - 1, Size.Y - 1};
    SMALL_RECT Small;
    BOOL Success = FALSE;

    if (Size.X <= 0 || Size.Y <= 0 || Size.X > PTY_MAX_COLUMNS ||
        Size.X * Size.Y > PTY_MAX_CELLS)
        return FALSE;
    EnterCriticalSection(&ScreenLock);
    if (!GetConsoleScreenBufferInfo(ConsoleOut, &Info)) goto Done;
    /* The window must fit both the old and new backing buffer. */
    Small = Rect;
    Small.Right = min(Small.Right, Info.dwSize.X - 1);
    Small.Bottom = min(Small.Bottom, Info.dwSize.Y - 1);
    if (!SetConsoleWindowInfo(ConsoleOut, TRUE, &Small) ||
        !SetConsoleScreenBufferSize(ConsoleOut, Size) ||
        !SetConsoleWindowInfo(ConsoleOut, TRUE, &Rect))
        goto Done;
    Success = TRUE;
Done:
    ++Generation;
    LeaveCriticalSection(&ScreenLock);
    return Success;
}

static void
ClearScreen(BOOL KeepCursor)
{
    CONSOLE_SCREEN_BUFFER_INFO Info;
    COORD Origin = {0, 0};
    DWORD Length, Written;
    EnterCriticalSection(&ScreenLock);
    if (GetConsoleScreenBufferInfo(ConsoleOut, &Info))
    {
        if (KeepCursor)
        {
            SMALL_RECT Row = {0, Info.dwCursorPosition.Y, Info.dwSize.X - 1, Info.dwCursorPosition.Y};
            CHAR_INFO Fill = {{L' '}, Info.wAttributes};
            ScrollConsoleScreenBufferW(ConsoleOut, &Row, NULL, Origin, &Fill);
            Origin.Y = 1;
        }
        Length = (Info.dwSize.Y - Origin.Y) * Info.dwSize.X;
        FillConsoleOutputCharacterW(ConsoleOut, L' ', Length, Origin, &Written);
        FillConsoleOutputAttribute(ConsoleOut, Info.wAttributes, Length, Origin, &Written);
        Origin.X = KeepCursor ? Info.dwCursorPosition.X : 0;
        Origin.Y = 0;
        SetConsoleCursorPosition(ConsoleOut, Origin);
        ++Generation;
    }
    LeaveCriticalSection(&ScreenLock);
}

static DWORD WINAPI
Signals(void *Pipe)
{
    WORD Id, Arg;
    COORD Size;
    ULONGLONG Parent;

    while (ReadExact(Pipe, &Id, sizeof(Id)))
    {
        switch (Id)
        {
            case PTY_SIGNAL_RESIZE:
                if (!ReadExact(Pipe, &Size, sizeof(Size))) return 1;
                Resize(Size);
                break;
            case PTY_SIGNAL_CLEAR:
                if (!ReadExact(Pipe, &Arg, sizeof(Arg))) return 1;
                ClearScreen(Arg != 0);
                break;
            case PTY_SIGNAL_SHOWHIDE:
                if (!ReadExact(Pipe, &Arg, sizeof(Arg))) return 1;
                break;
            case PTY_SIGNAL_REPARENT:
                /* A headless host has no visible window to reparent. */
                if (!ReadExact(Pipe, &Parent, sizeof(Parent))) return 1;
                break;
            default:
                return 1;
        }
    }
    return 0;
}

static DWORD WINAPI InputThread(void *Param);
static DWORD WINAPI OutputThread(void *Param);

static HANDLE
ParseHandle(const WCHAR *Arg)
{
    WCHAR *End;
    ULONGLONG Number = _wcstoui64(Arg, &End, 0);
    if (End == Arg || *End || !Number || Number != (ULONG_PTR)Number) return NULL;
    return (HANDLE)(ULONG_PTR)Number;
}

int WINAPI
wWinMain(HINSTANCE Instance, HINSTANCE Previous, PWSTR CmdLine, int Show)
{
    HANDLE Server = NULL, Signal = NULL, Reader, Writer, Control;
    COORD Size = {0, 0};
    BOOL Headless = FALSE;
    DWORD Bytes, HasReference, Pids[2], Mode;
    int i;

    for (i = 1; i < __argc; ++i)
    {
        const WCHAR *Arg = __wargv[i];
        if (!wcscmp(Arg, L"--headless")) Headless = TRUE;
        else if (!wcscmp(Arg, L"--inheritcursor")) InheritCursor = TRUE;
        else if (!wcscmp(Arg, L"--ambiguousIsWide")) continue;
        else if (++i >= __argc) return ERROR_INVALID_PARAMETER;
        else if (!wcscmp(Arg, L"--server")) Server = ParseHandle(__wargv[i]);
        else if (!wcscmp(Arg, L"--signal")) Signal = ParseHandle(__wargv[i]);
        else if (!wcscmp(Arg, L"--textMeasurement")) continue;
        else if (!wcscmp(Arg, L"--width") || !wcscmp(Arg, L"--height"))
        {
            WCHAR *End;
            long Value = wcstol(__wargv[i], &End, 10);
            if (*End || Value <= 0 || Value > SHRT_MAX) return ERROR_INVALID_PARAMETER;
            if (Arg[2] == L'w') Size.X = (SHORT)Value;
            else Size.Y = (SHORT)Value;
        }
        else return ERROR_INVALID_PARAMETER;
    }
    if (!Headless || !Server || !Signal || !Size.X || !Size.Y) return ERROR_INVALID_PARAMETER;
    Input = GetStdHandle(STD_INPUT_HANDLE);
    Output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(Signal) != FILE_TYPE_PIPE) return ERROR_INVALID_HANDLE;

    if (!AllocConsole()) return GetLastError();
    ShowWindow(GetConsoleWindow(), SW_HIDE);
    SetConsoleCtrlHandler(NULL, TRUE);
    ConsoleIn = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, 0, NULL);
    ConsoleOut = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_EXISTING, 0, NULL);
    if (ConsoleIn == INVALID_HANDLE_VALUE || ConsoleOut == INVALID_HANDLE_VALUE) return ERROR_INVALID_HANDLE;
    /* A pseudoconsole accepts both Win32 screen operations and VT output.
     * Interpret the latter before sampling the shared screen buffer. */
    if (GetConsoleMode(ConsoleOut, &Mode))
        SetConsoleMode(ConsoleOut, Mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    InitializeCriticalSection(&ScreenLock);
    if (!Resize(Size)) return ERROR_INVALID_PARAMETER;

    FinishOutput = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!FinishOutput) return GetLastError();
    Reader = CreateThread(NULL, 0, InputThread, NULL, 0, NULL);
    Writer = CreateThread(NULL, 0, OutputThread, NULL, 0, NULL);
    Control = CreateThread(NULL, 0, Signals, Signal, 0, NULL);
    if (!Reader || !Writer || !Control) return ERROR_NOT_ENOUGH_MEMORY;
    CloseHandle(Reader);
    if (!DeviceIoControl(Server, IOCTL_CONDRV_BIND_HOST, NULL, 0, NULL, 0, &Bytes, NULL))
        return GetLastError();

    /* A launcher may release its Reference once the client has attached.
     * Check the reference first so an attach in progress keeps us alive. */
    while (WaitForSingleObject(Control, 200) == WAIT_TIMEOUT)
    {
        if (DeviceIoControl(Server, IOCTL_CONDRV_HAS_REFERENCE, NULL, 0,
                            &HasReference, sizeof(HasReference), &Bytes, NULL) &&
            !HasReference && GetConsoleProcessList(Pids, ARRAYSIZE(Pids)) == 1)
            break;
    }
    CloseHandle(Control);
    /* A short-lived client may exit between screen samples. Request one
     * last snapshot, but bound the wait if the pipe is already full. */
    SetEvent(FinishOutput);
    WaitForSingleObject(Writer, 500);
    CloseHandle(Writer);
    /* Use the console's normal CTRL_CLOSE_EVENT dispatch. */
    if (GetConsoleProcessList(Pids, ARRAYSIZE(Pids)) > 1)
        PostMessageW(GetConsoleWindow(), WM_CLOSE, 0, 0);
    return 0;
}

static void
Key(WORD KeyCode, WCHAR Char, DWORD State)
{
    INPUT_RECORD Events[2] = {0};
    KEY_EVENT_RECORD *Event = &Events[0].Event.KeyEvent;
    DWORD Written, Mode;

    if (Char == 3 && GetConsoleMode(ConsoleIn, &Mode) && (Mode & ENABLE_PROCESSED_INPUT))
    {
        GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
        return;
    }
    Events[0].EventType = KEY_EVENT;
    Event->bKeyDown = TRUE;
    Event->wRepeatCount = 1;
    Event->wVirtualKeyCode = KeyCode;
    Event->wVirtualScanCode = MapVirtualKeyW(KeyCode, MAPVK_VK_TO_VSC);
    Event->uChar.UnicodeChar = Char;
    Event->dwControlKeyState = State;
    Events[1] = Events[0];
    Events[1].Event.KeyEvent.bKeyDown = FALSE;
    WriteConsoleInputW(ConsoleIn, Events, 2, &Written);
}

static void
Character(WCHAR Ch)
{
    SHORT Mapped;
    DWORD State = 0;
    switch (Ch)
    {
        case '\n':
        case '\r': Key(VK_RETURN, '\r', 0); return;
        case 0x7f:
        case '\b': Key(VK_BACK, '\b', 0); return;
        case '\t': Key(VK_TAB, '\t', 0); return;
        case 0x1b: Key(VK_ESCAPE, Ch, 0); return;
    }
    if (Ch > 0 && Ch <= 26)
    {
        Key('A' + Ch - 1, Ch, LEFT_CTRL_PRESSED);
        return;
    }
    Mapped = VkKeyScanW(Ch);
    if (Mapped == -1) Mapped = VK_PACKET;
    if (Mapped & 0x100) State |= SHIFT_PRESSED;
    if (Mapped & 0x200) State |= LEFT_CTRL_PRESSED;
    if (Mapped & 0x400) State |= LEFT_ALT_PRESSED;
    Key(LOBYTE(Mapped), Ch, State);
}

static void
HandleEscape(const char *Seq, BYTE Final)
{
    static const WORD Keys[] = {VK_UP, VK_DOWN, VK_RIGHT, VK_LEFT, 0, VK_END, 0, VK_HOME};
    WORD Code = 0;
    if (Final >= 'A' && Final <= 'H') Code = Keys[Final - 'A'];
    else if (Final == '~')
    {
        static const WORD Nav[] = {0, VK_HOME, VK_INSERT, VK_DELETE, VK_END, VK_PRIOR, VK_NEXT};
        int Index = atoi(Seq);
        if (Index > 0 && Index < (int)ARRAYSIZE(Nav)) Code = Nav[Index];
    }
    else if (Final == 'R' && InterlockedCompareExchange(&InheritCursor, 0, 0))
    {
        int Row, Col;
        if (sscanf(Seq, "%d;%d", &Row, &Col) == 2 &&
            Row > 0 && Row <= SHRT_MAX && Col > 0 && Col <= SHRT_MAX)
        {
            COORD Cursor = {(SHORT)(Col - 1), (SHORT)(Row - 1)};
            SetConsoleCursorPosition(ConsoleOut, Cursor);
            InterlockedExchange(&InheritCursor, FALSE);
        }
    }
    if (Code) Key(Code, 0, ENHANCED_KEY);
}

/* Both a UTF-8 character and a CSI sequence may straddle pipe reads. */
static DWORD WINAPI
InputThread(void *Param)
{
    BYTE Buffer[512], Ch;
    char Sequence[32], Utf8[4];
    DWORD Bytes, i, Mode;
    unsigned int Pending = 0, Have = 0, Esc = 0, Length = 0;
    BOOL CR = FALSE;
    WCHAR Wide[2];
    int Len;

    while (ReadFile(Input, Buffer, sizeof(Buffer), &Bytes, NULL) && Bytes)
    {
        BOOL VtInput = GetConsoleMode(ConsoleIn, &Mode) && (Mode & ENABLE_VIRTUAL_TERMINAL_INPUT);
        for (i = 0; i < Bytes; ++i)
        {
            Ch = Buffer[i];
            if (Esc == 1)
            {
                if (Ch == '[' || Ch == 'O')
                {
                    Esc = 2;
                    Length = 0;
                    continue;
                }
                Character(0x1b);
                Esc = 0;
            }
            if (Esc == 2)
            {
                if (Ch >= 0x40 && Ch <= 0x7e)
                {
                    Sequence[Length] = 0;
                    HandleEscape(Sequence, Ch);
                    Esc = 0;
                }
                else if (Length < sizeof(Sequence) - 1) Sequence[Length++] = Ch;
                else Esc = 0;
                continue;
            }
            if (Pending && (Ch & 0xc0) != 0x80)
            {
                Character(0xfffd);
                Pending = Have = 0;
            }
            if (Ch == 0x1b && !VtInput) { Esc = 1; continue; }
            if (Ch == '\n' && CR) { CR = FALSE; continue; }
            CR = Ch == '\r';
            if (Ch < 128) { Character(Ch); continue; }
            if (!Pending)
            {
                if (Ch < 0xc2 || Ch > 0xf4) { Character(0xfffd); continue; }
                Pending = Ch < 0xe0 ? 2 : Ch < 0xf0 ? 3 : 4;
            }
            Utf8[Have++] = Ch;
            if (Have != Pending) continue;
            Len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, Utf8, Have, Wide, 2);
            Character(Len ? Wide[0] : 0xfffd);
            if (Len == 2) Character(Wide[1]);
            Have = Pending = 0;
        }
    }
    return 0;
}

static int
Color(WORD Attr, int Base)
{
    return Base + ((Attr & 8) ? 60 : 0) + ((Attr & 4) >> 2) + (Attr & 2) + ((Attr & 1) << 2);
}

/* Snapshot in bounded chunks (CSRSS capture buffers have a size limit).
 * Never block a resize or shutdown on a slow output reader. */
static DWORD WINAPI
OutputThread(void *Param)
{
    CONSOLE_SCREEN_BUFFER_INFO Info;
    CONSOLE_CURSOR_INFO Cursor;
    CHAR_INFO *Cells = NULL, *Last = NULL, *Swap;
    COORD Size = {0}, OldPos = {-1, -1}, Origin = {0};
    BOOL Visible = TRUE, Refresh;
    LONG LastGeneration = -1;
    char *Line = NULL;
    int x, y, End, Length, Rows, Attr;
    DWORD Count;

    if (InterlockedCompareExchange(&InheritCursor, 0, 0) && !WriteAll("\033[6n", 4))
        return 1;
    for (;;)
    {
        BOOL Final = WaitForSingleObject(FinishOutput, 0) == WAIT_OBJECT_0;
        EnterCriticalSection(&ScreenLock);
        if (!GetConsoleScreenBufferInfo(ConsoleOut, &Info) ||
            !GetConsoleCursorInfo(ConsoleOut, &Cursor))
        {
            LeaveCriticalSection(&ScreenLock);
            return 1;
        }
        Refresh = LastGeneration != Generation ||
                  Size.X != Info.dwSize.X || Size.Y != Info.dwSize.Y;
        LastGeneration = Generation;
        if (Refresh)
        {
            Size = Info.dwSize;
            Count = (DWORD)Size.X * Size.Y;
            if (!Count || Count > PTY_MAX_CELLS || Size.X > PTY_MAX_COLUMNS)
            {
                LeaveCriticalSection(&ScreenLock);
                return 1;
            }
            free(Cells);
            free(Last);
            free(Line);
            Cells = malloc(Count * sizeof(*Cells));
            Last = calloc(Count, sizeof(*Last));
            Line = malloc(Size.X * 24 + 128);
            if (!Cells || !Last || !Line)
            {
                LeaveCriticalSection(&ScreenLock);
                return 1;
            }
        }
        Rows = max(1, 2048 / Size.X);
        for (y = 0; y < Size.Y; y += Rows)
        {
            COORD Block = {Size.X, min(Rows, Size.Y - y)};
            SMALL_RECT Rect = {0, y, Size.X - 1, y + Block.Y - 1};
            if (!ReadConsoleOutputW(ConsoleOut, Cells + y * Size.X, Block, Origin, &Rect))
                break;
        }
        LeaveCriticalSection(&ScreenLock);
        if (y < Size.Y)
        {
            if (Final) return 1;
            LastGeneration = -1;
            WaitForSingleObject(FinishOutput, 30);
            continue;
        }

        if (Refresh && !WriteAll("\033[0m\033[2J", 8)) return 1;
        for (y = 0; y < Size.Y; ++y)
        {
            CHAR_INFO *Row = Cells + y * Size.X;
            CHAR_INFO *Old = Last + y * Size.X;
            if (!Refresh && !memcmp(Row, Old, Size.X * sizeof(*Row))) continue;
            End = Size.X;
            while (End && Row[End-1].Char.UnicodeChar == L' ' && Row[End-1].Attributes == 7) --End;
            if (Refresh && !End) continue;
            Length = sprintf(Line, "\033[%d;1H", y + 1);
            Attr = -1;
            for (x = 0; x < End; ++x)
            {
                WCHAR Ch[2] = { Row[x].Char.UnicodeChar };
                int Units = 1;
                if (Attr != Row[x].Attributes)
                {
                    Attr = Row[x].Attributes;
                    Length += sprintf(Line + Length, "\033[%d;%dm", Color(Attr, 30), Color(Attr >> 4, 40));
                }
                if (Ch[0] < 0x20 || Ch[0] == 0x7f) Ch[0] = L' ';
                if (Ch[0] >= 0xd800 && Ch[0] <= 0xdbff && x + 1 < End &&
                    Row[x + 1].Char.UnicodeChar >= 0xdc00 && Row[x + 1].Char.UnicodeChar <= 0xdfff)
                {
                    Ch[1] = Row[++x].Char.UnicodeChar;
                    Units = 2;
                }
                Length += WideCharToMultiByte(CP_UTF8, 0, Ch, Units, Line + Length, 4, NULL, NULL);
            }
            if (End < Size.X) Length += sprintf(Line + Length, "\033[0m\033[K");
            if (!WriteAll(Line, Length)) return 1;
            OldPos.X = -1;
        }
        if (Refresh || OldPos.X != Info.dwCursorPosition.X ||
            OldPos.Y != Info.dwCursorPosition.Y || Visible != Cursor.bVisible)
        {
            OldPos = Info.dwCursorPosition;
            Visible = Cursor.bVisible;
            Length = sprintf(Line, "\033[%d;%dH\033[?25%c", OldPos.Y + 1, OldPos.X + 1, Visible ? 'h' : 'l');
            if (!WriteAll(Line, Length)) return 1;
        }
        if (Final) return 0;
        Swap = Last;
        Last = Cells;
        Cells = Swap;
        WaitForSingleObject(FinishOutput, 30);
    }
}
