/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

typedef struct _PTY_OUTPUT
{
    CHAR_INFO *Cells;       /* ScrolledRows rows, then Size.Y rows of the screen */
    ULONG Capacity;         /* of Cells */
    ULONG ScrolledRows;
    COORD Size;
    COORD Cursor;
    BOOL CursorVisible;
} PTY_OUTPUT;

BOOL AllocHeadlessConsole(void);

/* Takes the rows that have scrolled off since the last call and the screen */
BOOL GetPtyOutput(PTY_OUTPUT *Output);
