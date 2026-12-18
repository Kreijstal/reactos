/*
 * PROJECT:     ReactOS FindStr Command
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Searches for strings in files
 * COPYRIGHT:   Copyright 2012 Qian Hong
 *              Copyright 2023 Zhiyi Zhang for CodeWeavers
 *              (option parsing and regular expressions, from Wine's findstr)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <io.h>
#include <fcntl.h>
#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <winuser.h>

#include "resource.h"

#define MAXSTRING 8192

typedef struct _FINDSTR_STRING
{
    char *String;
    struct _FINDSTR_STRING *Next;
} FINDSTR_STRING;

typedef struct _FINDSTR_OPTIONS
{
    FINDSTR_STRING *Strings;
    BOOL CaseSensitive;
    BOOL RegularExpression;
    BOOL AtStart;           /* /B */
    BOOL AtEnd;             /* /E */
    BOOL WholeLine;         /* /X */
    BOOL Invert;            /* /V */
    BOOL LineNumbers;       /* /N */
    BOOL OnlyFileNames;     /* /M */
} FINDSTR_OPTIONS;

static int __cdecl findstr_error(UINT Id, ...)
{
    WCHAR Format[MAXSTRING];
    va_list Args;
    int Ret;

    LoadStringW(GetModuleHandleW(NULL), Id, Format, ARRAYSIZE(Format));
    va_start(Args, Id);
    Ret = vfwprintf(stderr, Format, Args);
    va_end(Args);
    return Ret;
}

static char *strdupWA(const WCHAR *Src)
{
    int Length = WideCharToMultiByte(GetOEMCP(), 0, Src, -1, NULL, 0, NULL, NULL);
    char *Dst = malloc(Length);
    if (Dst)
        WideCharToMultiByte(GetOEMCP(), 0, Src, -1, Dst, Length, NULL, NULL);
    return Dst;
}

static BOOL add_string(FINDSTR_STRING **Head, const WCHAR *String)
{
    FINDSTR_STRING *New, **Ptr;

    New = calloc(1, sizeof(*New));
    if (!New)
        return FALSE;
    New->String = strdupWA(String);
    if (!New->String)
    {
        free(New);
        return FALSE;
    }
    for (Ptr = Head; *Ptr; Ptr = &(*Ptr)->Next)
        ;
    *Ptr = New;
    return TRUE;
}

static inline BOOL match_char(char c1, char c2, BOOL CaseSensitive)
{
    if (CaseSensitive)
        return c1 == c2;
    return tolower((unsigned char)c1) == tolower((unsigned char)c2);
}

/* Literal match of Sub at Str; with AnchorEnd it must also end the line */
static BOOL match_literal_here(const char *Str, const char *Sub, BOOL AnchorEnd, BOOL CaseSensitive)
{
    while (*Sub)
    {
        if (!*Str || !match_char(*Str, *Sub, CaseSensitive))
            return FALSE;
        Str++;
        Sub++;
    }
    return !AnchorEnd || !*Str;
}

static inline BOOL is_op(char c, const char *RegExp, UINT Pos)
{
    if (!Pos)
        return (*RegExp == c);
    return (RegExp[Pos] == c && RegExp[Pos - 1] != '\\');
}

static BOOL match_star(char, const char *, const char *, UINT, BOOL, BOOL);

/* The line ends at '\0' when /E or /X stripped it, else at its newline */
static inline BOOL at_line_end(const char *Str, BOOL AnchorEnd)
{
    if (AnchorEnd)
        return !*Str;
    return (Str[0] == '\n' || (Str[0] == '\r' && Str[1] == '\n'));
}

static BOOL match_here(const char *Str, const char *RegExp, UINT Pos, BOOL AnchorEnd, BOOL CaseSensitive)
{
    if (RegExp[Pos] == '\\' && RegExp[Pos + 1])
        Pos++;
    if (!RegExp[Pos])
        return !AnchorEnd || !*Str;
    if (is_op('*', RegExp, Pos + 1))
        return match_star(RegExp[Pos], Str, RegExp, Pos + 2, AnchorEnd, CaseSensitive);
    if (is_op('$', RegExp, Pos) && !RegExp[Pos + 1])
        return at_line_end(Str, AnchorEnd);
    if (*Str && (is_op('.', RegExp, Pos) || match_char(*Str, RegExp[Pos], CaseSensitive)))
        return match_here(Str + 1, RegExp, Pos + 1, AnchorEnd, CaseSensitive);
    return FALSE;
}

static BOOL match_star(char c, const char *Str, const char *RegExp, UINT Pos, BOOL AnchorEnd, BOOL CaseSensitive)
{
    do
    {
        if (match_here(Str, RegExp, Pos, AnchorEnd, CaseSensitive))
            return TRUE;
    } while (*Str && (match_char(*Str++, c, CaseSensitive) || c == '.'));
    return FALSE;
}

static BOOL match_string(const char *Line, const char *String, const FINDSTR_OPTIONS *Options)
{
    BOOL AnchorStart = Options->AtStart || Options->WholeLine;
    BOOL AnchorEnd = Options->AtEnd || Options->WholeLine;
    const char *Str = Line;

    if (!Options->RegularExpression)
    {
        do
        {
            if (match_literal_here(Str, String, AnchorEnd, Options->CaseSensitive))
                return TRUE;
        } while (!AnchorStart && *Str++);
        return FALSE;
    }

    if (String[0] == '\\' && String[1] == '<')
        return match_here(Str, String, 2, AnchorEnd, Options->CaseSensitive);
    if (String[0] == '^')
        return match_here(Str, String, 1, AnchorEnd, Options->CaseSensitive);
    do
    {
        if (match_here(Str, String, 0, AnchorEnd, Options->CaseSensitive))
            return TRUE;
    } while (!AnchorStart && *Str++);
    return FALSE;
}

static BOOL match_line(const char *Line, const FINDSTR_OPTIONS *Options)
{
    char Content[MAXSTRING];
    const char *Subject = Line;
    const FINDSTR_STRING *String;

    if (Options->AtEnd || Options->WholeLine)
    {
        /* The end of the line is before its line break */
        size_t Length = strlen(Line);
        if (Length && Line[Length - 1] == '\n')
            Length--;
        if (Length && Line[Length - 1] == '\r')
            Length--;
        memcpy(Content, Line, Length);
        Content[Length] = '\0';
        Subject = Content;
    }

    for (String = Options->Strings; String; String = String->Next)
    {
        if (match_string(Subject, String->String, Options))
            return TRUE;
    }
    return FALSE;
}

/* Returns TRUE if a line was printed */
static BOOL search_file(FILE *File, const char *Prefix, const FINDSTR_OPTIONS *Options)
{
    char Line[MAXSTRING];
    ULONG LineNumber = 0;
    BOOL Found = FALSE;

    while (fgets(Line, ARRAYSIZE(Line), File))
    {
        LineNumber++;
        if (match_line(Line, Options) == Options->Invert)
            continue;

        Found = TRUE;
        if (Options->OnlyFileNames)
        {
            printf("%s\r\n", Prefix ? Prefix : "(standard input)");
            break;
        }
        if (Prefix)
            printf("%s:", Prefix);
        if (Options->LineNumbers)
            printf("%lu:", LineNumber);
        printf("%s", Line);
        if (File == stdin && Line[0] && Line[strlen(Line) - 1] != '\n')
            printf("\r\n");
    }
    return Found;
}

/* Searches the files that Spec names; returns FALSE if none could be opened */
static BOOL search_spec(const WCHAR *Spec, BOOL ShowNames, const FINDSTR_OPTIONS *Options, BOOL *Found)
{
    WCHAR Path[MAX_PATH];
    WIN32_FIND_DATAW FindData;
    HANDLE hFind;
    const WCHAR *FileName;
    size_t DirLength;
    BOOL Opened = FALSE;

    FileName = max(wcsrchr(Spec, L'\\'), wcsrchr(Spec, L'/'));
    if (!FileName)
        FileName = wcschr(Spec, L':');
    DirLength = FileName ? (size_t)(FileName - Spec + 1) : 0;

    hFind = FindFirstFileW(Spec, &FindData);
    if (hFind == INVALID_HANDLE_VALUE)
    {
        findstr_error(IDS_CANNOT_OPEN, Spec);
        return FALSE;
    }
    do
    {
        FILE *File;
        char *Prefix;

        if (FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        if (DirLength + wcslen(FindData.cFileName) >= ARRAYSIZE(Path))
            continue;
        memcpy(Path, Spec, DirLength * sizeof(WCHAR));
        wcscpy(Path + DirLength, FindData.cFileName);

        File = _wfopen(Path, L"rb");
        if (!File)
        {
            findstr_error(IDS_CANNOT_OPEN, Path);
            continue;
        }
        Opened = TRUE;
        Prefix = (ShowNames || Options->OnlyFileNames) ? strdupWA(Path) : NULL;
        if (search_file(File, Prefix, Options))
            *Found = TRUE;
        free(Prefix);
        fclose(File);
    } while (FindNextFileW(hFind, &FindData));
    FindClose(hFind);
    return Opened;
}

int wmain(int argc, WCHAR *argv[])
{
    FINDSTR_OPTIONS Options = { NULL, TRUE, TRUE };
    FINDSTR_STRING *String;
    BOOL HasString = FALSE, Found = FALSE, ShowNames;
    int FirstFile = 0, FileCount = 0, Ret = 1, i, j;

    if (argc == 1)
    {
        findstr_error(IDS_BAD_COMMAND_LINE);
        return 2;
    }

    for (i = 1; i < argc; i++)
    {
        if (argv[i][0] == L'/')
        {
            if (argv[i][1] == L'\0')
            {
                findstr_error(IDS_BAD_COMMAND_LINE);
                Ret = 2;
                goto Done;
            }

            for (j = 1; argv[i][j] != L'\0'; j++)
            {
                switch (towupper(argv[i][j]))
                {
                    case L'?':
                    {
                        WCHAR Usage[4096];
                        LoadStringW(GetModuleHandleW(NULL), IDS_USAGE, Usage, ARRAYSIZE(Usage));
                        wprintf(L"%s\n", Usage);
                        Ret = 0;
                        goto Done;
                    }
                    case L'C':
                        if (argv[i][j + 1] == L':')
                        {
                            /* /C:string is one search string, spaces included */
                            WCHAR *Ptr = argv[i] + j + 2, *Start;
                            if (*Ptr == L'"')
                                Ptr++;
                            Start = Ptr;
                            while (*Ptr != L'"' && *Ptr != L'\0')
                                Ptr++;
                            *Ptr = L'\0';
                            j = (int)(Ptr - argv[i]) - 1;
                            if (!add_string(&Options.Strings, Start))
                                goto NoMemory;
                            HasString = TRUE;
                        }
                        break;
                    case L'I': Options.CaseSensitive = FALSE; break;
                    case L'L': Options.RegularExpression = FALSE; break;
                    case L'R': Options.RegularExpression = TRUE; break;
                    case L'B': Options.AtStart = TRUE; break;
                    case L'E': Options.AtEnd = TRUE; break;
                    case L'X': Options.WholeLine = TRUE; break;
                    case L'V': Options.Invert = TRUE; break;
                    case L'N': Options.LineNumbers = TRUE; break;
                    case L'M': Options.OnlyFileNames = TRUE; break;
                    default:
                        findstr_error(IDS_IGNORED, argv[i][j]);
                        break;
                }
            }
        }
        else if (!HasString)
        {
            /* A plain argument is a list of search strings separated by spaces */
            WCHAR *Ptr = argv[i];
            while (*Ptr)
            {
                WCHAR *Start;
                while (*Ptr == L' ')
                    Ptr++;
                if (!*Ptr)
                    break;
                Start = Ptr;
                while (*Ptr && *Ptr != L' ')
                    Ptr++;
                if (*Ptr)
                    *Ptr++ = L'\0';
                if (!add_string(&Options.Strings, Start))
                    goto NoMemory;
                HasString = TRUE;
            }
        }
        else
        {
            if (!FirstFile)
                FirstFile = i;
            FileCount++;
        }
    }

    if (!HasString)
    {
        findstr_error(IDS_BAD_COMMAND_LINE);
        Ret = 2;
        goto Done;
    }

    _setmode(_fileno(stdout), _O_BINARY);

    if (!FileCount)
    {
        _setmode(_fileno(stdin), _O_BINARY);
        Found = search_file(stdin, NULL, &Options);
    }
    else
    {
        /* Each line found is preceded by its file name when more than one
         * file may be searched */
        ShowNames = (FileCount > 1);
        for (i = FirstFile; i < argc; i++)
        {
            if (argv[i][0] != L'/' && wcspbrk(argv[i], L"*?"))
                ShowNames = TRUE;
        }
        for (i = FirstFile; i < argc; i++)
        {
            if (argv[i][0] == L'/')
                continue;
            search_spec(argv[i], ShowNames, &Options, &Found);
        }
    }
    Ret = Found ? 0 : 1;
    goto Done;

NoMemory:
    Ret = 2;
Done:
    while ((String = Options.Strings) != NULL)
    {
        Options.Strings = String->Next;
        free(String->String);
        free(String);
    }
    return Ret;
}
