/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         GPLv2+ - See COPYING in the top level directory
 * PURPOSE:         Supplemental tests for Winetests' Event Logging functions
 * PROGRAMMER:      Hermes Belusca-Maito
 */

#include "precomp.h"

START_TEST(eventlog_supp)
{
    static struct
    {
        /* Input */
        ULONG MaxDataSize;

        /* Output for Windows <= 2k3 | Windows Vista+ (or "old" ReactOS) */
        struct
        {
            BOOL  Success;
            DWORD LastError;
        } Result[2];
    } Tests[] =
    {
        /*
         * Tests for the different RPC boundaries on Windows.
         * See also the "ReportEvent" API on MSDN, section "Return value", at:
         * https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-reporteventa
         * for more details.
         */
        { 0xF000, { {TRUE, ERROR_SUCCESS}, {TRUE , ERROR_SUCCESS} } },
        { 0xF001, { {TRUE, ERROR_SUCCESS}, {FALSE, RPC_S_INVALID_BOUND} } },

        { 0x3FF66, { {TRUE, ERROR_SUCCESS}, {FALSE, RPC_S_INVALID_BOUND} } },
        { 0x3FF67, { {TRUE, ERROR_SUCCESS}, {FALSE, RPC_S_INVALID_BOUND} } },
        { 0x3FF68, { {TRUE, ERROR_SUCCESS}, {FALSE, RPC_S_INVALID_BOUND} } },

        /* Show that the maximum data size for an event can be as big as 0x3FFFF */
        { 0x3FFFE, { {TRUE, ERROR_SUCCESS /* or FALSE, ERROR_INVALID_PARAMETER on Win2k3 */}, {FALSE, RPC_S_INVALID_BOUND} } },
        { 0x3FFFF, { {TRUE, ERROR_SUCCESS /* or FALSE, ERROR_INVALID_PARAMETER on Win2k3 */}, {FALSE, RPC_S_INVALID_BOUND} } },
        { 0x40000, { {FALSE, RPC_X_BAD_STUB_DATA}, {FALSE, RPC_S_INVALID_BOUND} } },
    };

    UINT i;
    BOOL Success;
    DWORD LastError;
    HANDLE hEventLog;
    PVOID Data;

    /* We use the "Application" log for the different tests! */
    hEventLog = OpenEventLogW(NULL, L"Application");
    ok(hEventLog != NULL, "OpenEventLogW(NULL, L\"Application\") failed with error %lu\n", GetLastError());
    if (!hEventLog)
        return;

    for (i = 0; i < ARRAYSIZE(Tests); ++i)
    {
        Data = HeapAlloc(GetProcessHeap(), 0, Tests[i].MaxDataSize);
        ok(Data != NULL, "Failed to allocate memory for data of size %lu\n", Tests[i].MaxDataSize);
        if (Data)
        {
            RtlFillMemory(Data, Tests[i].MaxDataSize, 0xCA);

            ClearEventLog(hEventLog, NULL);

            SetLastError(ERROR_SUCCESS);
            Success = ReportEventW(hEventLog, EVENTLOG_INFORMATION_TYPE, 1, 1, NULL, 0, Tests[i].MaxDataSize, NULL, Data);
            LastError = GetLastError();
            /* Small adjustment */
            if (LastError == ERROR_ENVVAR_NOT_FOUND)
                LastError = ERROR_SUCCESS;

            ok( ( (Success == Tests[i].Result[0].Success) && (LastError == Tests[i].Result[0].LastError) ) ||
                broken( (Success == FALSE) && (LastError == ERROR_INVALID_PARAMETER) /* For Win2k3, see above */) // ||
                // broken( (Success == Tests[i].Result[1].Success) && (LastError == Tests[i].Result[1].LastError) /* For Vista+ */)
                ,
               "ReportEventW(%u) returned 0x%x with last error %lu, expected %s with last error %lu\n",
               i, Success, LastError, (Tests[i].Result[0].Success ? "TRUE" : "FALSE"), Tests[i].Result[0].LastError);

            HeapFree(GetProcessHeap(), 0, Data);
        }
    }

    ClearEventLog(hEventLog, NULL);

    CloseEventLog(hEventLog);
}

static void TestReadAfterClear(BOOL Ansi, DWORD OldDataSize)
{
    static LPCWSTR Strings[] = { L"Some text", L"More text" };
    HANDLE hEventLog;
    BYTE Data[1000];
    PEVENTLOGRECORD Record;
    DWORD Count, Read, Needed, Size, LastError, i;
    BOOL Success;

    hEventLog = OpenEventLogW(NULL, L"Application");
    ok(hEventLog != NULL, "OpenEventLogW failed with error %lu\n", GetLastError());
    if (!hEventLog)
        return;

    Success = ClearEventLogW(hEventLog, NULL);
    ok(Success, "ClearEventLogW failed with error %lu\n", GetLastError());

    /* Fill the log with events of one size... */
    RtlFillMemory(Data, sizeof(Data), 0x0C);
    for (i = 0; i < 5; i++)
    {
        Success = ReportEventW(hEventLog, EVENTLOG_INFORMATION_TYPE, 1, 1 + i, NULL, 0, OldDataSize, NULL, Data);
        ok(Success, "ReportEventW failed with error %lu\n", GetLastError());
    }

    /* ... then clear it, and write events of another size */
    Success = ClearEventLogW(hEventLog, NULL);
    ok(Success, "ClearEventLogW failed with error %lu\n", GetLastError());

    Count = 0xdeadbeef;
    Success = GetNumberOfEventLogRecords(hEventLog, &Count);
    ok(Success, "GetNumberOfEventLogRecords failed with error %lu\n", GetLastError());
    ok(Count == 0, "Expected an empty log, got %lu records\n", Count);

    for (i = 0; i < 5; i++)
    {
        Success = ReportEventW(hEventLog, EVENTLOG_WARNING_TYPE, 2, 101 + i, NULL, 2, 0, Strings, NULL);
        ok(Success, "ReportEventW failed with error %lu\n", GetLastError());
    }
    CloseEventLog(hEventLog);

    /* The log must contain the new events only */
    hEventLog = OpenEventLogW(NULL, L"Application");
    ok(hEventLog != NULL, "OpenEventLogW failed with error %lu\n", GetLastError());
    if (!hEventLog)
        return;

    for (i = 0; i < 5; i++)
    {
        Record = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Record));
        if (!Record)
            break;

        Read = Needed = 0xdeadbeef;
        SetLastError(0xdeadbeef);
        Success = Ansi ? ReadEventLogA(hEventLog, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_FORWARDS_READ,
                                       0, Record, sizeof(*Record), &Read, &Needed)
                       : ReadEventLogW(hEventLog, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_FORWARDS_READ,
                                       0, Record, sizeof(*Record), &Read, &Needed);
        LastError = GetLastError();
        HeapFree(GetProcessHeap(), 0, Record);
        ok(!Success, "%lu: Expected failure\n", i);
        ok(LastError == ERROR_INSUFFICIENT_BUFFER, "%lu: Got error %lu\n", i, LastError);
        ok(Needed > sizeof(*Record) && Needed < 1000, "%lu: Got needed size %lu\n", i, Needed);
        if (Success || LastError != ERROR_INSUFFICIENT_BUFFER ||
            Needed <= sizeof(*Record) || Needed >= 1000)
        {
            break;
        }

        Size = Needed;
        Record = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
        if (!Record)
            break;

        Success = Ansi ? ReadEventLogA(hEventLog, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_FORWARDS_READ,
                                       0, Record, Size, &Read, &Needed)
                       : ReadEventLogW(hEventLog, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_FORWARDS_READ,
                                       0, Record, Size, &Read, &Needed);
        ok(Success, "%lu: ReadEventLog failed with error %lu\n", i, GetLastError());
        if (Success)
        {
            ok(Record->Length == Read, "%lu: Got length %lu, read %lu\n", i, Record->Length, Read);
            ok(Record->EventID == 101 + i, "%lu: Got event %lu\n", i, Record->EventID);
            ok(Record->EventType == EVENTLOG_WARNING_TYPE, "%lu: Got type %u\n", i, Record->EventType);
            ok(Record->NumStrings == 2, "%lu: Got %u strings\n", i, Record->NumStrings);
            ok(Record->DataLength == 0, "%lu: Got %lu bytes of data\n", i, Record->DataLength);
        }
        HeapFree(GetProcessHeap(), 0, Record);
        if (!Success)
            break;
    }

    ClearEventLogW(hEventLog, NULL);
    CloseEventLog(hEventLog);
}

START_TEST(ClearEventLog)
{
    static const DWORD Sizes[] = { 0, 4, 60, 200, 1000 };
    UINT i;

    /* A log that was cleared must not find its old events again */
    for (i = 0; i < ARRAYSIZE(Sizes); i++)
    {
        TestReadAfterClear(FALSE, Sizes[i]);
        TestReadAfterClear(TRUE, Sizes[i]);
    }
}
