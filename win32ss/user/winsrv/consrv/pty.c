/* SPDX-License-Identifier: GPL-2.0-or-later
 * Output of pseudo consoles.
 *
 * The headless host (conhost.exe) looks at the screen from time to time and
 * sends what has changed. A fast program scrolls more than a screen off in
 * between, so the rows that go are kept here until the host has them.
 */
#include <consrv.h>

/* If the host falls behind by that many rows, programs have to wait */
#define PTY_MAX_ROWS 2000

typedef struct _PTY_ROW
{
    LIST_ENTRY ListEntry;
    SHORT Width;
    CHAR_INFO Cells[ANYSIZE_ARRAY];
} PTY_ROW, *PPTY_ROW;

static VOID
ConioPtyFreeRows(PCONSRV_CONSOLE Console)
{
    while (!IsListEmpty(&Console->PtyRows))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Console->PtyRows);
        ConsoleFreeHeap(CONTAINING_RECORD(Entry, PTY_ROW, ListEntry));
    }
    Console->PtyRowCount = 0;
    if (Console->PauseFlags & PAUSED_FROM_PTY)
        ConioUnpause(Console, PAUSED_FROM_PTY);
}

/* Called when the first row of a buffer is about to scroll off */
VOID
ConioPtyKeepRow(PCONSRV_CONSOLE Console, PTEXTMODE_SCREEN_BUFFER Buff)
{
    SHORT Width = Buff->ScreenBufferSize.X;
    PPTY_ROW Row;

    /* In a buffer larger than its window that row need not have been seen */
    if (!Console->PtyKeepRows || (PCONSOLE_SCREEN_BUFFER)Buff != Console->ActiveBuffer ||
        Buff->ViewSize.X != Width || Buff->ViewSize.Y != Buff->ScreenBufferSize.Y)
    {
        return;
    }

    Row = ConsoleAllocHeap(0, FIELD_OFFSET(PTY_ROW, Cells[Width]));
    if (!Row)
        return;
    Row->Width = Width;
    RtlCopyMemory(Row->Cells, ConioCoordToPointer(Buff, 0, 0), Width * sizeof(CHAR_INFO));
    InsertTailList(&Console->PtyRows, &Row->ListEntry);

    /* The current write goes on, the next ones wait */
    if (++Console->PtyRowCount >= PTY_MAX_ROWS)
        ConioPause(Console, PAUSED_FROM_PTY);
}

VOID
ConioPtyRemoveHost(PCONSRV_CONSOLE Console)
{
    Console->PtyHost = NULL;
    Console->PtyKeepRows = FALSE;
    Console->PtyHostGone = TRUE;
    ConioPtyFreeRows(Console);

    /* Nobody can see or use this console any more, however the host ended */
    ConSrvCloseConsoleProcesses(Console);
}

/* API_NUMBER: ConsolepGetPtyOutput */
CON_API(SrvGetPtyOutput,
        CONSOLE_GETPTYOUTPUT, GetPtyOutputRequest)
{
    PTEXTMODE_SCREEN_BUFFER Buff;
    PCHAR_INFO Cells, Cell;
    PLIST_ENTRY Entry;
    ULONG Count, Capacity = GetPtyOutputRequest->CellCount;
    COORD Size;
    SHORT x, y;
    NTSTATUS Status;

    if (ProcessData != Console->PtyHost)
        return STATUS_ACCESS_DENIED;
    if (Console->ActiveBuffer == NULL || GetType(Console->ActiveBuffer) != TEXTMODE_BUFFER)
        return STATUS_INVALID_DEVICE_STATE;

    Buff = (PTEXTMODE_SCREEN_BUFFER)Console->ActiveBuffer;
    Size = Buff->ViewSize;
    Console->PtyKeepRows = TRUE;

    Count = (Console->PtyRowCount + Size.Y) * Size.X;
    GetPtyOutputRequest->CellCount = Count;
    if (Capacity < Count)
        return STATUS_BUFFER_TOO_SMALL;

    Cells = Cell = ConsoleAllocHeap(0, Count * sizeof(CHAR_INFO));
    if (!Cells)
        return STATUS_NO_MEMORY;

    for (Entry = Console->PtyRows.Flink; Entry != &Console->PtyRows; Entry = Entry->Flink)
    {
        PPTY_ROW Row = CONTAINING_RECORD(Entry, PTY_ROW, ListEntry);

        /* The width can have changed since */
        x = min(Row->Width, Size.X);
        RtlCopyMemory(Cell, Row->Cells, x * sizeof(CHAR_INFO));
        for (; x < Size.X; ++x)
        {
            Cell[x].Char.UnicodeChar = L' ';
            Cell[x].Attributes = Buff->ScreenDefaultAttrib;
        }
        Cell += Size.X;
    }
    for (y = 0; y < Size.Y; ++y)
    {
        RtlCopyMemory(Cell, ConioCoordToPointer(Buff, Buff->ViewOrigin.X, Buff->ViewOrigin.Y + y),
                      Size.X * sizeof(CHAR_INFO));
        Cell += Size.X;
    }

    Status = NtWriteVirtualMemory(ProcessData->Process->ProcessHandle,
                                  (PVOID)GetPtyOutputRequest->Cells,
                                  Cells, Count * sizeof(CHAR_INFO), NULL);
    ConsoleFreeHeap(Cells);
    if (!NT_SUCCESS(Status))
        return Status;

    GetPtyOutputRequest->ScrolledRows = Console->PtyRowCount;
    GetPtyOutputRequest->Size = Size;
    x = Buff->CursorPosition.X - Buff->ViewOrigin.X;
    y = Buff->CursorPosition.Y - Buff->ViewOrigin.Y;
    GetPtyOutputRequest->CursorVisible = Buff->CursorInfo.bVisible &&
                                         x >= 0 && x < Size.X && y >= 0 && y < Size.Y;
    GetPtyOutputRequest->CursorPosition.X = min(max(x, 0), Size.X - 1);
    GetPtyOutputRequest->CursorPosition.Y = min(max(y, 0), Size.Y - 1);

    /* The host has them now; this also lets waiting programs go on */
    ConioPtyFreeRows(Console);
    return STATUS_SUCCESS;
}
