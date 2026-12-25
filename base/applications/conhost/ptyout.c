/* SPDX-License-Identifier: GPL-2.0-or-later
 * Private call to the console server for the output of our console.
 */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winreg.h>
#include <wincon.h>
#include <wincon_undoc.h>
#include <winuser.h>
#include <stdlib.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <csr/csr.h>
#include <win/conmsg.h>
#include <winioctl.h>
#include <drivers/condrv/pty.h>
#include "ptyout.h"

/* The console server takes this from the process that allocates the console.
 * Programs with their own copy of winconpty (Windows Terminal) start us with
 * documented startup flags only, so nobody but us can set it. */
BOOL
AllocHeadlessConsole(void)
{
    PRTL_USER_PROCESS_PARAMETERS Params = NtCurrentPeb()->ProcessParameters;

    Params->WindowFlags |= PTY_HOST_STARTUP_FLAG | STARTF_USESHOWWINDOW;
    Params->ShowWindowFlags = SW_HIDE;
    return AllocConsole();
}

BOOL
GetPtyOutput(PTY_OUTPUT *Output)
{
    CONSOLE_API_MESSAGE Message;
    PCONSOLE_GETPTYOUTPUT Request = &Message.Data.GetPtyOutputRequest;

    for (;;)
    {
        Request->ConsoleHandle = TO_LPC_HANDLE(NtCurrentPeb()->ProcessParameters->ConsoleHandle);
        Request->Cells = Output->Cells;
        Request->CellCount = Output->Capacity;
        CsrClientCallServer((PCSR_API_MESSAGE)&Message, NULL,
                            CSR_CREATE_API_NUMBER(CONSRV_SERVERDLL_INDEX, ConsolepGetPtyOutput),
                            sizeof(*Request));
        if (Message.Status != STATUS_BUFFER_TOO_SMALL)
            break;

        /* Leave some room, a busy program goes on meanwhile */
        free(Output->Cells);
        Output->Capacity = Request->CellCount + Request->CellCount / 2;
        Output->Cells = malloc(Output->Capacity * sizeof(*Output->Cells));
        if (!Output->Cells)
        {
            Output->Capacity = 0;
            return FALSE;
        }
    }
    if (!NT_SUCCESS(Message.Status))
        return FALSE;

    Output->ScrolledRows = Request->ScrolledRows;
    Output->Size = Request->Size;
    Output->Cursor = Request->CursorPosition;
    Output->CursorVisible = Request->CursorVisible;
    return TRUE;
}
