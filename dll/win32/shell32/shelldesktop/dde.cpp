/*
 * Shell DDE Handling
 *
 * Copyright 2004 Robert Shearman
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "shelldesktop.h"
#include <ddeml.h>
#include <strsafe.h>

WINE_DEFAULT_DEBUG_CHANNEL(shelldde);

typedef DWORD(CALLBACK * pfnCommandHandler)(PWSTR strCommand, PWSTR strPath, LPITEMIDLIST pidl, INT unkS);

struct DDECommandHandler
{
    WCHAR Command[32];
    pfnCommandHandler Handler;
};

extern DDECommandHandler HandlerList [];
extern const int HandlerListLength;

/* DDE Instance ID */
static DWORD dwDDEInst;

/* String handles */
static HSZ hszProgmanTopic;
static HSZ hszProgmanService;
static HSZ hszShell;
static HSZ hszAppProperties;
static HSZ hszFolders;
static HSZ hszGroups;

static BOOL bInitialized;

static WCHAR *strndupW(const WCHAR *src, DWORD len)
{
    WCHAR *dest;
    if (!src) return NULL;
    dest = (WCHAR *)malloc((len + 1) * sizeof(*dest));
    if (dest)
    {
        memcpy(dest, src, len * sizeof(WCHAR));
        dest[len] = '\0';
    }
    return dest;
}

static WCHAR *combine_path(const WCHAR *directory, const WCHAR *name, const WCHAR *extension, BOOL sanitize)
{
    WCHAR *path;
    size_t len, i;

    len = wcslen(directory) + 1 + wcslen(name);
    if (extension) len += wcslen(extension);
    path = (WCHAR *)malloc((len + 1) * sizeof(WCHAR));
    if (!path) return NULL;

    if (sanitize)
    {
        WCHAR *sanitized_name = _wcsdup(name);
        if (!sanitized_name)
        {
            free(path);
            return NULL;
        }

        for (i = 0; i < wcslen(name); i++)
        {
            if (name[i] < ' ' || wcschr(L"*/:<>?\\|", name[i]))
                sanitized_name[i] = '_';
        }

        PathCombineW(path, directory, sanitized_name);
        free(sanitized_name);
    }
    else
    {
        PathCombineW(path, directory, name);
    }

    if (extension)
        wcscat(path, extension);

    return path;
}

/* Returned string must be freed by caller */
static WCHAR *get_programs_path(const WCHAR *name, BOOL sanitize)
{
    WCHAR programs[MAX_PATH];

    if (!SHGetSpecialFolderPathW(NULL, programs, CSIDL_PROGRAMS, TRUE))
        return NULL;

    return combine_path(programs, name, NULL, sanitize);
}

static BOOL Dde_OnConnect(HSZ hszTopic, HSZ hszService)
{
    WCHAR szTopic[MAX_PATH];
    WCHAR szService[MAX_PATH];

    DdeQueryStringW(dwDDEInst, hszTopic, szTopic, _countof(szTopic), CP_WINUNICODE);
    DdeQueryStringW(dwDDEInst, hszService, szService, _countof(szService), CP_WINUNICODE);

    TRACE("Dde_OnConnect: topic=%S, service=%S\n", szTopic, szService);

    return TRUE;
}

static void Dde_OnConnectConfirm(HCONV hconv, HSZ hszTopic, HSZ hszService)
{
    WCHAR szTopic[MAX_PATH];
    WCHAR szService[MAX_PATH];

    DdeQueryStringW(dwDDEInst, hszTopic, szTopic, _countof(szTopic), CP_WINUNICODE);
    DdeQueryStringW(dwDDEInst, hszService, szService, _countof(szService), CP_WINUNICODE);

    TRACE("Dde_OnConnectConfirm: hconv=%p, topic=%S, service=%S\n", hconv, szTopic, szService);
}

static BOOL Dde_OnWildConnect(HSZ hszTopic, HSZ hszService)
{
    WCHAR szTopic[MAX_PATH];
    WCHAR szService[MAX_PATH];

    DdeQueryStringW(dwDDEInst, hszTopic, szTopic, _countof(szTopic), CP_WINUNICODE);
    DdeQueryStringW(dwDDEInst, hszService, szService, _countof(szService), CP_WINUNICODE);

    TRACE("Dde_OnWildConnect: topic=%S, service=%S\n", szTopic, szService);

    return FALSE;
}

static HDDEDATA Dde_OnRequest(UINT uFmt, HCONV hconv, HSZ hszTopic, HSZ hszItem)
{
    WCHAR szTopic[MAX_PATH];
    WCHAR szItem[MAX_PATH];

    DdeQueryStringW(dwDDEInst, hszTopic, szTopic, _countof(szTopic), CP_WINUNICODE);
    DdeQueryStringW(dwDDEInst, hszItem, szItem, _countof(szItem), CP_WINUNICODE);

    TRACE("Dde_OnRequest: uFmt=%d, hconv=%p, topic=%S, item=%S\n", uFmt, hconv, szTopic, szItem);

    if (hszTopic == hszProgmanTopic && hszItem == hszGroups && uFmt == CF_TEXT)
    {
        /* The program groups, one per line */
        WCHAR *programs;
        WIN32_FIND_DATAW finddata;
        HANDLE hfind;
        int len = 1;
        WCHAR *groups_data = (WCHAR *)malloc(sizeof(WCHAR)), *new_groups_data;
        char *groups_dataA;
        HDDEDATA ret = NULL;

        if (!groups_data) return NULL;
        groups_data[0] = 0;
        programs = get_programs_path(L"*", FALSE);
        if (!programs)
        {
            free(groups_data);
            return NULL;
        }
        hfind = FindFirstFileW(programs, &finddata);
        if (hfind != INVALID_HANDLE_VALUE)
        {
            do
            {
                if ((finddata.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                    wcscmp(finddata.cFileName, L".") && wcscmp(finddata.cFileName, L".."))
                {
                    len += lstrlenW(finddata.cFileName) + 2;
                    new_groups_data = (WCHAR *)realloc(groups_data, len * sizeof(WCHAR));
                    if (!new_groups_data)
                    {
                        free(groups_data);
                        free(programs);
                        FindClose(hfind);
                        return NULL;
                    }
                    groups_data = new_groups_data;
                    lstrcatW(groups_data, finddata.cFileName);
                    lstrcatW(groups_data, L"\r\n");
                }
            } while (FindNextFileW(hfind, &finddata));
            FindClose(hfind);
        }

        len = WideCharToMultiByte(CP_ACP, 0, groups_data, -1, NULL, 0, NULL, NULL);
        groups_dataA = (char *)malloc(len);
        if (groups_dataA)
        {
            WideCharToMultiByte(CP_ACP, 0, groups_data, -1, groups_dataA, len, NULL, NULL);
            ret = DdeCreateDataHandle(dwDDEInst, (BYTE *)groups_dataA, len, 0, hszGroups, uFmt, 0);
        }

        free(groups_dataA);
        free(groups_data);
        free(programs);
        return ret;
    }
    else if (hszTopic == hszProgmanTopic && hszItem == hszProgmanService && uFmt == CF_TEXT)
    {
        /* Some applications expect data and cannot handle NULL */
        static BYTE groups_data[] = "\r\n";
        return DdeCreateDataHandle(dwDDEInst, groups_data, sizeof(groups_data), 0, hszProgmanService, uFmt, 0);
    }

    return NULL;
}

/* The Program Manager commands: they manage the program groups (the folders
   of the start menu) and their items (shortcuts) */
static DWORD PROGMAN_OnExecute(WCHAR *command, int argc, WCHAR **argv)
{
    static WCHAR *last_group;
    DWORD len;

    if (!_wcsicmp(command, L"CreateGroup"))
    {
        WCHAR *path;

        if (argc < 1) return DDE_FNOTPROCESSED;

        path = get_programs_path(argv[0], TRUE);
        if (!path) return DDE_FNOTPROCESSED;

        CreateDirectoryW(path, NULL);
        ShellExecuteW(NULL, NULL, path, NULL, NULL, SW_SHOWNORMAL);

        free(last_group);
        last_group = path;
    }
    else if (!_wcsicmp(command, L"DeleteGroup"))
    {
        WCHAR *path, *path2;
        SHFILEOPSTRUCTW shfos = {0};
        int ret;

        if (argc < 1) return DDE_FNOTPROCESSED;

        path = get_programs_path(argv[0], TRUE);
        if (!path) return DDE_FNOTPROCESSED;

        /* Double null-terminated */
        path2 = (WCHAR *)malloc((lstrlenW(path) + 2) * sizeof(*path));
        if (!path2)
        {
            free(path);
            return DDE_FNOTPROCESSED;
        }
        lstrcpyW(path2, path);
        path2[lstrlenW(path) + 1] = 0;

        shfos.wFunc = FO_DELETE;
        shfos.pFrom = path2;
        /* A DDE server cannot show UI: the client would time out */
        shfos.fFlags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;

        ret = SHFileOperationW(&shfos);

        free(path2);
        free(path);

        if (ret || shfos.fAnyOperationsAborted) return DDE_FNOTPROCESSED;
    }
    else if (!_wcsicmp(command, L"ShowGroup"))
    {
        WCHAR *path;

        /* Win32 requires the second parameter to be present but seems to
         * ignore its actual value. */
        if (argc < 2) return DDE_FNOTPROCESSED;

        path = get_programs_path(argv[0], TRUE);
        if (!path) return DDE_FNOTPROCESSED;

        ShellExecuteW(NULL, NULL, path, NULL, NULL, SW_SHOWNORMAL);

        free(last_group);
        last_group = path;
    }
    else if (!_wcsicmp(command, L"AddItem"))
    {
        WCHAR *target, *space = NULL, *path, *name;
        CComPtr<IShellLinkW> link;
        CComPtr<IPersistFile> file;
        HRESULT hres;

        if (argc < 1 || !last_group) return DDE_FNOTPROCESSED;

        hres = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARG(IShellLinkW, &link));
        if (FAILED(hres)) return DDE_FNOTPROCESSED;

        target = _wcsdup(argv[0]);
        if (!target) return DDE_FNOTPROCESSED;
        while (!(len = SearchPathW(NULL, target, L".exe", 0, NULL, NULL)))
        {
            /* progressively remove words from the end of the command line until we get a valid file name */
            space = wcsrchr(target, ' ');
            if (!space)
            {
                free(target);
                return DDE_FNOTPROCESSED;
            }
            *space = 0;
        }
        path = (WCHAR *)malloc(len * sizeof(WCHAR));
        if (!path)
        {
            free(target);
            return DDE_FNOTPROCESSED;
        }
        SearchPathW(NULL, target, L".exe", len, path, NULL);
        link->SetPath(path);
        if (space) link->SetArguments(argv[0] + (space - target) + 1);
        free(target);
        free(path);

        if (argc >= 2) link->SetDescription(argv[1]);
        if (argc >= 4) link->SetIconLocation(argv[2], wcstol(argv[3], NULL, 10));
        if (argc >= 7) link->SetWorkingDirectory(argv[6]);
        if (argc >= 8) link->SetHotkey((WORD)wcstol(argv[7], NULL, 10));
        if (argc >= 9)
        {
            if (wcstol(argv[8], NULL, 10) == 0) link->SetShowCmd(SW_SHOWMINNOACTIVE);
            else if (wcstol(argv[8], NULL, 10) == 1) link->SetShowCmd(SW_SHOWNORMAL);
        }

        hres = link->QueryInterface(IID_PPV_ARG(IPersistFile, &file));
        if (FAILED(hres)) return DDE_FNOTPROCESSED;

        if (argc >= 2)
        {
            name = combine_path(last_group, argv[1], L".lnk", TRUE);
        }
        else
        {
            WCHAR *filename = _wcsdup(PathFindFileNameW(argv[0]));
            if (!filename) return DDE_FNOTPROCESSED;
            WCHAR *ext = PathFindExtensionW(filename);
            *ext = '\0';
            name = combine_path(last_group, filename, L".lnk", TRUE);
            free(filename);
        }
        if (!name) return DDE_FNOTPROCESSED;

        hres = file->Save(name, TRUE);
        free(name);

        if (FAILED(hres)) return DDE_FNOTPROCESSED;
    }
    else if (!_wcsicmp(command, L"DeleteItem") || !_wcsicmp(command, L"ReplaceItem"))
    {
        WCHAR *name;
        BOOL ret;

        if (argc < 1 || !last_group) return DDE_FNOTPROCESSED;

        name = combine_path(last_group, argv[0], L".lnk", FALSE);
        if (!name) return DDE_FNOTPROCESSED;
        ret = DeleteFileW(name);
        free(name);

        if (!ret) return DDE_FNOTPROCESSED;
    }
    else if (!_wcsicmp(command, L"ExitProgman"))
    {
        /* do nothing */
    }
    else
    {
        FIXME("unhandled command %S\n", command);
        return DDE_FNOTPROCESSED;
    }
    return DDE_FACK;
}

/* Parses and runs a sequence of [Command(arg, ...)] for the Progman topic */
static DWORD PROGMAN_ParseCommand(WCHAR *command)
{
    WCHAR *opcode = NULL, **argv = NULL, **new_argv, *p;
    int argc = 0, i;
    DWORD ret = DDE_FACK;

    while (*command == ' ') command++;

    if (*command != '[') goto error;
    while (*command == '[')
    {
        argc = 0;
        argv = NULL;

        command++;
        while (*command == ' ') command++;
        if (!(p = wcspbrk(command, L" ,()[]\""))) goto error;

        opcode = strndupW(command, (DWORD)(p - command));
        if (!opcode) goto error;

        command = p;
        while (*command == ' ') command++;
        if (*command == '(')
        {
            command++;

            while (*command != ')')
            {
                while (*command == ' ') command++;
                if (*command == '"')
                {
                    command++;
                    if (!(p = wcschr(command, '"'))) goto error;
                }
                else
                {
                    if (!(p = wcspbrk(command, L",()[]"))) goto error;
                    while (p > command && p[-1] == ' ') p--;
                }

                new_argv = (WCHAR **)realloc(argv, (argc + 1) * sizeof(*argv));
                if (!new_argv) goto error;
                argv = new_argv;
                argv[argc] = strndupW(command, (DWORD)(p - command));
                if (!argv[argc]) goto error;
                argc++;

                command = p;
                if (*command == '"') command++;
                while (*command == ' ') command++;
                if (*command == ',') command++;
                else if (*command != ')') goto error;
            }
            command++;

            while (*command == ' ') command++;
        }

        if (*command != ']') goto error;
        command++;
        while (*command == ' ') command++;

        ret = PROGMAN_OnExecute(opcode, argc, argv);

        free(opcode);
        opcode = NULL;
        for (i = 0; i < argc; i++) free(argv[i]);
        free(argv);
        argv = NULL;
        argc = 0;

        if (ret == DDE_FNOTPROCESSED) break;
    }

    return ret;

error:
    ERR("failed to parse command\n");
    free(opcode);
    for (i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return DDE_FNOTPROCESSED;
}

static LPITEMIDLIST _ILReadFromSharedMemory(PCWSTR strField)
{
    LPITEMIDLIST ret = NULL;

    // Ensure it really is an IDLIST-formatted parameter
    // Format for IDLIST params: ":pid:shared"
    if (*strField != L':')
        return NULL;

    HANDLE hData = UlongToHandle(StrToIntW(strField + 1));
    PWSTR strSecond = StrChrW(strField + 1, L':');

    if (strSecond)
    {
        int pid = StrToIntW(strSecond + 1);
        void* pvShared = SHLockShared(hData, pid);
        if (pvShared)
        {
            ret = ILClone((LPCITEMIDLIST) pvShared);
            SHUnlockShared(pvShared);
            SHFreeShared(hData, pid);
        }
    }
    return ret;
}

static DWORD Dde_OnExecute(HCONV hconv, HSZ hszTopic, HDDEDATA hdata)
{
    WCHAR szTopic[MAX_PATH];
    WCHAR szCommand[MAX_PATH];
    WCHAR *pszCommand;

    DdeQueryStringW(dwDDEInst, hszTopic, szTopic, _countof(szTopic), CP_WINUNICODE);

    if (hszTopic == hszProgmanTopic)
    {
        WCHAR *command;
        DWORD len, ret;

        len = DdeGetData(hdata, NULL, 0, 0);
        if (!len) return DDE_FNOTPROCESSED;
        command = (WCHAR *)malloc(len + sizeof(WCHAR));
        if (!command) return DDE_FNOTPROCESSED;
        DdeGetData(hdata, (BYTE *)command, len, 0);
        command[len / sizeof(WCHAR)] = 0;

        ret = PROGMAN_ParseCommand(command);

        free(command);
        return ret;
    }

    pszCommand = (WCHAR*) DdeAccessData(hdata, NULL);
    if (!pszCommand)
        return DDE_FNOTPROCESSED;

    StringCchCopyW(szCommand, _countof(szCommand), pszCommand);

    DdeUnaccessData(hdata);

    TRACE("Dde_OnExecute: hconv=%p, topic=%S, command=%S\n", hconv, szTopic, pszCommand);

    /*
    [ViewFolder("%l", %I, %S)]    -- Open a folder in standard mode
    [ExploreFolder("%l", %I, %S)] -- Open a folder in "explore" mode (file tree is shown to the left by default)
    [FindFolder("%l", %I)]        -- Open a folder in "find" mode (search panel is shown to the left by default)
    [ShellFile("%1","%1",%S)]     -- Execute the contents of the specified .SCF file

    Approximate grammar (Upper names define rules, <lower> names define terminals, single-quotes are literals):

        Rules
            Command = ('[' Function ']') | Function
            Function = <identifier> '(' Parameters ')'
            Parameters = (<quoted-string> (',' <idlist> (',' <number>)?)?)?

        Terminals
            <identifier> =  [a-zA-Z]+
            <quoted-string> = \"([^\"]|\\.)\"
            <idlist> = \:[0-9]+\:[0-9]+
            <number> = [0-9]+
    */

    WCHAR Command[MAX_PATH] = L"";
    WCHAR Path[MAX_PATH] = L"";
    LPITEMIDLIST IdList = NULL;
    INT UnknownParameter = 0;

    // Simplified parsing (assumes the command will not be TOO broken):

    PWSTR cmd = szCommand;
    //    1. if starts with [, skip first char
    if (*cmd == L'[')
        cmd++;

    if (*cmd == L']')
    {
        ERR("Empty command. Nothing to run.\n");
        return DDE_FNOTPROCESSED;
    }

    // Read until first (, and take text before ( as command name
    {
        PWSTR cmdEnd = StrChrW(cmd, L'(');

        if (!cmdEnd)
        {
            ERR("Could not find '('. Invalid command.\n");
            return DDE_FNOTPROCESSED;
        }

        *cmdEnd = 0;

        StringCchCopy(Command, _countof(Command), cmd);

        cmd = cmdEnd + 1;
    }

    // Read first param after (, expecting quoted string
    if (*cmd != L')')
    {
        // Copy unescaped string
        PWSTR dst = Path;
        BOOL isQuote = FALSE;

        PWSTR arg = cmd;

        while (*arg && (isQuote || *arg != L','))
        {
            if (*arg == L'"')
            {
                isQuote = !isQuote;
                if (isQuote && arg != cmd) // do not copy the " at the beginning of the string
                {
                    *(dst++) = L'"';
                }
            }
            else
            {
                *(dst++) = *arg;
            }

            arg++;
        }

        cmd = arg + 1;

        while (*cmd == L' ')
            cmd++;
    }

    // Read second param, expecting an idlist in shared memory
    if (*cmd != L')')
    {
        if (*cmd != ':')
        {
            ERR("Expected ':'. Invalid command.\n");
            return DDE_FNOTPROCESSED;
        }

        PWSTR idlistEnd = StrChrW(cmd, L',');

        if (!idlistEnd)
            idlistEnd = StrChrW(cmd, L')');

        if (!idlistEnd)
        {
            ERR("Expected ',' or ')'. Invalid command.\n");
            return DDE_FNOTPROCESSED;
        }

        IdList = _ILReadFromSharedMemory(cmd);

        cmd = idlistEnd + 1;
    }

    // Read third param, expecting an integer
    if (*cmd != L')')
    {
        UnknownParameter = StrToIntW(cmd);
    }

    TRACE("Parse end: cmd=%S, S=%d, pidl=%p, path=%S\n", Command, UnknownParameter, IdList, Path);

    // Find handler in list
    for (int i = 0; i < HandlerListLength; i++)
    {
        DDECommandHandler & handler = HandlerList[i];
        if (StrCmpW(handler.Command, Command) == 0)
        {
            return handler.Handler(Command, Path, IdList, UnknownParameter);
        }
    }

    // No handler found
    ERR("Unknown command %S\n", Command);
    return DDE_FNOTPROCESSED;
}

static void Dde_OnDisconnect(HCONV hconv)
{
    TRACE("Dde_OnDisconnect: hconv=%p\n", hconv);
}

static HDDEDATA CALLBACK DdeCallback(
    UINT uType,
    UINT uFmt,
    HCONV hconv,
    HSZ hsz1,
    HSZ hsz2,
    HDDEDATA hdata,
    ULONG_PTR dwData1,
    ULONG_PTR dwData2)
{
    switch (uType)
    {
    case XTYP_CONNECT:
        return (HDDEDATA) (DWORD_PTR) Dde_OnConnect(hsz1, hsz2);
    case XTYP_CONNECT_CONFIRM:
        Dde_OnConnectConfirm(hconv, hsz1, hsz2);
        return NULL;
    case XTYP_WILDCONNECT:
        return (HDDEDATA) (DWORD_PTR) Dde_OnWildConnect(hsz1, hsz2);
    case XTYP_REQUEST:
        return Dde_OnRequest(uFmt, hconv, hsz1, hsz2);
    case XTYP_EXECUTE:
        return (HDDEDATA) (DWORD_PTR) Dde_OnExecute(hconv, hsz1, hdata);
    case XTYP_DISCONNECT:
        Dde_OnDisconnect(hconv);
        return NULL;
    case XTYP_REGISTER:
        return NULL;
    default:
        WARN("DdeCallback: unknown uType=%d\n", uType);
        return NULL;
    }
}
/*************************************************************************
 * ShellDDEInit (SHELL32.@)
 *
 * Registers the Shell DDE services with the system so that applications
 * can use them.
 *
 * PARAMS
 *  bInit [I] TRUE to initialize the services, FALSE to uninitialize.
 *
 * RETURNS
 *  Nothing.
 */
EXTERN_C void WINAPI ShellDDEInit(BOOL bInit)
{
    TRACE("ShellDDEInit bInit = %s\n", bInit ? "TRUE" : "FALSE");

    if (bInit && !bInitialized)
    {
        DdeInitializeW(&dwDDEInst, DdeCallback, CBF_FAIL_ADVISES | CBF_FAIL_POKES, 0);

        hszProgmanTopic = DdeCreateStringHandleW(dwDDEInst, L"Progman", CP_WINUNICODE);
        hszProgmanService = DdeCreateStringHandleW(dwDDEInst, L"Progman", CP_WINUNICODE);
        hszShell = DdeCreateStringHandleW(dwDDEInst, L"Shell", CP_WINUNICODE);
        hszAppProperties = DdeCreateStringHandleW(dwDDEInst, L"AppProperties", CP_WINUNICODE);
        hszFolders = DdeCreateStringHandleW(dwDDEInst, L"Folders", CP_WINUNICODE);
        hszGroups = DdeCreateStringHandleW(dwDDEInst, L"Groups", CP_WINUNICODE);

        if (hszProgmanTopic && hszProgmanService &&
            hszShell && hszAppProperties && hszFolders && hszGroups &&
            DdeNameService(dwDDEInst, hszFolders, 0, DNS_REGISTER) &&
            DdeNameService(dwDDEInst, hszProgmanService, 0, DNS_REGISTER) &&
            DdeNameService(dwDDEInst, hszShell, 0, DNS_REGISTER))
        {
            bInitialized = TRUE;
        }
    }
    else if (!bInit && bInitialized)
    {
        /* unregister all services */
        DdeNameService(dwDDEInst, 0, 0, DNS_UNREGISTER);

        if (hszGroups)
            DdeFreeStringHandle(dwDDEInst, hszGroups);
        if (hszFolders)
            DdeFreeStringHandle(dwDDEInst, hszFolders);
        if (hszAppProperties)
            DdeFreeStringHandle(dwDDEInst, hszAppProperties);
        if (hszShell)
            DdeFreeStringHandle(dwDDEInst, hszShell);
        if (hszProgmanService)
            DdeFreeStringHandle(dwDDEInst, hszProgmanService);
        if (hszProgmanTopic)
            DdeFreeStringHandle(dwDDEInst, hszProgmanTopic);

        DdeUninitialize(dwDDEInst);

        bInitialized = FALSE;
    }
}

static DWORD CALLBACK DDE_OnViewFolder(PWSTR strCommand, PWSTR strPath, LPITEMIDLIST pidl, INT unkS)
{
    if (!pidl)
        pidl = ILCreateFromPathW(strPath);

    if (!pidl)
        return DDE_FNOTPROCESSED;

    if (FAILED(SHOpenNewFrame(pidl, NULL, 0, 0)))
        return DDE_FNOTPROCESSED;

    return DDE_FACK;
}

static DWORD CALLBACK DDW_OnExploreFolder(PWSTR strCommand, PWSTR strPath, LPITEMIDLIST pidl, INT unkS)
{
    if (!pidl)
        pidl = ILCreateFromPathW(strPath);

    if (!pidl)
        return DDE_FNOTPROCESSED;

    if (FAILED(SHOpenNewFrame(pidl, NULL, 0, SH_EXPLORER_CMDLINE_FLAG_E)))
        return DDE_FNOTPROCESSED;

    return DDE_FACK;
}

static DWORD CALLBACK DDE_OnFindFolder(PWSTR strCommand, PWSTR strPath, LPITEMIDLIST pidl, INT unkS)
{
    UNIMPLEMENTED;
    return DDE_FNOTPROCESSED;
}

static DWORD CALLBACK DDE_OnShellFile(PWSTR strCommand, PWSTR strPath, LPITEMIDLIST pidl, INT unkS)
{
    UNIMPLEMENTED;
    return DDE_FNOTPROCESSED;
}

DDECommandHandler HandlerList [] = {

        { L"ViewFolder", DDE_OnViewFolder },
        { L"ExploreFolder", DDW_OnExploreFolder },
        { L"FindFolder", DDE_OnFindFolder },
        { L"ShellFile", DDE_OnShellFile }
};

const int HandlerListLength = _countof(HandlerList);
