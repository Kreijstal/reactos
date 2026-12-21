/* SPDX-License-Identifier: GPL-3.0-or-later
 * Native Bluetooth profile client for paired devices.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <wchar.h>
#include <bthsdpdef.h>
#include <bluetoothapis.h>
#include <libernt/drivers/bthlocal.h>
#include "profile.h"

int LeCommand(int argc, WCHAR **argv, uint64_t address);

enum ACTION
{
    SERIAL, PUSH, LIST, DOWNLOAD, UPLOAD, PHONEBOOK, MESSAGES, MESSAGE, SEND,
    SIM_STATUS, STATUS_HF, ANSWER, HANGUP, BUTTON
};

static const struct
{
    PCWSTR verb;
    int argc;
    enum ACTION action;
    USHORT service;
} Commands[] =
{
    {L"spp", 3, SERIAL, BT_SPP},
    {L"sap-status", 3, SIM_STATUS, BT_SAP},
    {L"push", 4, PUSH, BT_OPP},
    {L"ftp-list", 5, LIST, BT_FTP},
    {L"ftp-get", 5, DOWNLOAD, BT_FTP},
    {L"ftp-put", 5, UPLOAD, BT_FTP},
    {L"pbap", 5, PHONEBOOK, BT_PBAP},
    {L"map-list", 5, MESSAGES, BT_MAP},
    {L"map-get", 5, MESSAGE, BT_MAP},
    {L"map-send", 4, SEND, BT_MAP},
    {L"hfp-status", 3, STATUS_HF, BT_HFP_AG},
    {L"hfp-answer", 3, ANSWER, BT_HFP_AG},
    {L"hfp-hangup", 3, HANGUP, BT_HFP_AG},
    {L"hsp-button", 3, BUTTON, BT_HSP_AG}
};

static int Usage(void)
{
    puts("btprofile <command> <paired-address> [arguments]\n"
         "  spp | sap-status | hfp-status | hfp-answer | hfp-hangup | hsp-button\n"
         "  media <playing|paused|stopped> <title> <artist> <album>\n"
         "  pan-connect | pan-disconnect\n"
         "  push <local-file> | ftp-put <remote-path> <local-file>\n"
         "  ftp-get <remote-path> <output> | ftp-list <folder-or-/> <output.xml>\n"
         "  pbap <telecom/pb.vcf> <output.vcf>\n"
         "  map-list <inbox> <output.xml> | map-get <handle> <output.bmsg>\n"
         "  map-send <local.bmsg>\n"
         "  le-info | le-read or le-watch <service-uuid16> <characteristic-uuid16>\n"
         "  le-write <service-uuid16> <characteristic-uuid16> <value-hex>\n"
         "  auracast-add <source-address> <public|random> <sid-hex> <broadcast-id-hex>\n"
         "  auracast-stop <source-id-hex> | auracast-remove <source-id-hex>\n"
         "  mesh-send <type> <protected-pdu-hex> | mesh-receive\n"
         "Use btprofile le-list to list LE device addresses.");
    return 2;
}

static int ReadAll(void *context, uint8_t *data, size_t length)
{
    while (length)
    {
        DWORD done;
        if (!ReadFile(context, data, (DWORD)length, &done, NULL) || !done)
            return 0;
        data += done;
        length -= done;
    }
    return 1;
}

static int WriteAll(void *context, const uint8_t *data, size_t length)
{
    while (length)
    {
        DWORD done;
        if (!WriteFile(context, data, (DWORD)length, &done, NULL) || !done)
            return 0;
        data += done;
        length -= done;
    }
    return 1;
}

static int RadioRequest(DWORD code, void *input, DWORD length, ULONG *output)
{
    BLUETOOTH_FIND_RADIO_PARAMS params = {sizeof(params)};
    HANDLE radio;
    HBLUETOOTH_RADIO_FIND find;
    BOOL ok;
    DWORD returned;

    find = BluetoothFindFirstRadio(&params, &radio);
    if (!find)
        return 0;
    do
    {
        ok = DeviceIoControl(radio, code, input, length, output, output ? sizeof(*output) : 0, &returned, NULL);
        CloseHandle(radio);
        if (ok && (!output || (returned == sizeof(*output) && *output)))
            break;
        ok = FALSE;
    } while (BluetoothFindNextRadio(find, &radio));
    BluetoothFindRadioClose(find);
    return ok;
}

static int SetMedia(uint64_t address, WCHAR **args)
{
    BTHMINI_MEDIA media = {0};
    unsigned i;
    media.Address = address;
    if (!_wcsicmp(args[0], L"playing"))
        media.State = 1;
    else if (!_wcsicmp(args[0], L"paused"))
        media.State = 2;
    else if (_wcsicmp(args[0], L"stopped"))
        return Usage();
    for (i = 0; i < ARRAYSIZE(media.Length); ++i)
    {
        PCWSTR text = args[i + 1];
        if (!*text)
            continue;
        media.Length[i] = (UCHAR)WideCharToMultiByte(CP_UTF8, 0, text, (int)wcslen(text),
                                                     (char *)media.Text[i], sizeof(media.Text[i]), NULL, NULL);
        if (!media.Length[i])
        {
            fprintf(stderr, "Each field must fit in 96 UTF-8 bytes.\n");
            return 1;
        }
    }
    if (RadioRequest(IOCTL_BTHMINI_SET_MEDIA, &media, sizeof(media), NULL))
        return 0;
    fprintf(stderr, "No AVRCP target for that paired device.\n");
    return 1;
}

static HANDLE OpenPort(ULONG number)
{
    WCHAR path[32];
    COMMTIMEOUTS timeouts = {MAXDWORD, MAXDWORD, 15000, 0, 15000};
    DWORD attempt;
    HANDLE handle;
    _snwprintf(path, ARRAYSIZE(path), L"\\\\.\\COM%lu", number);
    for (attempt = 0; attempt < 50; ++attempt)
    {
        handle = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (handle != INVALID_HANDLE_VALUE)
        {
            if (SetCommTimeouts(handle, &timeouts))
                return handle;
            CloseHandle(handle);
            break;
        }
        /* The PDO may not have received START_DEVICE yet. */
        if (GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_NOT_READY)
            break;
        Sleep(100);
    }
    return INVALID_HANDLE_VALUE;
}

/* Return the leaf after selecting the parent directory relative to the
 * FTP root. SetPath never creates a folder. */
static PCWSTR SelectFolder(OBEX *s, PCWSTR path, BOOL listing)
{
    WCHAR component[256];
    PCWSTR slash;
    if (*path == '/')
        ++path;
    while (*path)
    {
        size_t length;
        slash = wcschr(path, '/');
        if (!slash && !listing)
            return path;
        length = slash ? (size_t)(slash - path) : wcslen(path);
        if (!length || length >= ARRAYSIZE(component))
            return NULL;
        memcpy(component, path, length * sizeof(WCHAR));
        component[length] = 0;
        if (!ObexSetPath(s, component))
            return NULL;
        path += length + (slash != NULL);
    }
    return listing ? L"" : NULL;
}

static int Transfer(OBEX *s, enum ACTION action, PCWSTR remote, PCWSTR local)
{
    static const uint8_t utf8[] = {0x14, 1, 1};
    static const uint8_t get_msg[] = {0x0a, 1, 0, 0x14, 1, 1};
    const uint8_t *params = NULL;
    size_t nparams = 0;
    const char *type = NULL;
    BT_STREAM file = {NULL, ReadAll, WriteAll};
    BOOL upload = action == PUSH || action == UPLOAD || action == SEND;
    LARGE_INTEGER size;
    int ok;

    if (action == PUSH)
    {
        PCWSTR p;
        remote = local;
        for (p = local; *p; ++p)
            if (*p == '\\' || *p == '/' || *p == ':')
                remote = p + 1;
        if (!*remote)
            return 0;
    }
    else if (action == DOWNLOAD || action == UPLOAD || action == LIST)
    {
        remote = SelectFolder(s, remote, action == LIST);
        if (!remote)
            return 0;
        if (action == LIST)
        {
            remote = NULL;
            type = "x-obex/folder-listing";
        }
    }
    else if (action == PHONEBOOK)
        type = "x-bt/phonebook";
    else if (action == MESSAGE)
    {
        type = "x-bt/message";
        params = get_msg;
        nparams = sizeof(get_msg);
    }
    else
    {
        if (!ObexSetPath(s, L"telecom") || !ObexSetPath(s, L"msg"))
            return 0;
        if (action == MESSAGES)
            type = "x-bt/MAP-msg-listing";
        else
        {
            remote = L"outbox";
            type = "x-bt/message";
            params = utf8;
            nparams = sizeof(utf8);
        }
    }

    file.context = CreateFileW(local, upload ? GENERIC_READ : GENERIC_WRITE, 0, NULL,
                               upload ? OPEN_EXISTING : CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file.context == INVALID_HANDLE_VALUE)
    {
        fprintf(stderr, "Cannot open local file (error %lu).\n", GetLastError());
        return 0;
    }
    if (upload)
        ok = GetFileSizeEx(file.context, &size) && size.HighPart == 0 &&
             ObexPut(s, remote, type, params, nparams, &file, size.LowPart);
    else
        ok = ObexGet(s, remote, type, params, nparams, &file);
    CloseHandle(file.context);
    if (!ok && !upload)
        DeleteFileW(local);
    return ok;
}

static void Report(const char *line)
{
    puts(line);
}

int wmain(int argc, WCHAR **argv)
{
    unsigned i;
    uint64_t address = 0;
    ULONG number;
    BTHMINI_RFCOMM_SERVICE request = {0};
    BT_STREAM stream = {NULL, ReadAll, WriteAll};
    enum ACTION action;
    int ok;

    if (argc == 2 && !_wcsicmp(argv[1], L"le-list"))
        return LeCommand(argc, argv, 0);
    if (argc < 3 || !BtAddress(argv[2], &address))
        return Usage();
    if (argc == 7 && !_wcsicmp(argv[1], L"media"))
        return SetMedia(address, argv + 3);
    if (argc == 3 && (!_wcsicmp(argv[1], L"pan-connect") || !_wcsicmp(argv[1], L"pan-disconnect")))
    {
        BTHMINI_PAN pan = {0};
        pan.Address = address;
        pan.Connect = !_wcsicmp(argv[1], L"pan-connect");
        if (!RadioRequest(IOCTL_BTHMINI_SET_PAN, &pan, sizeof(pan), NULL))
        {
            fprintf(stderr, "No Bluetooth network adapter for this paired device.\n");
            return 1;
        }
        puts("PAN request queued. Use ipconfig to check link and address.");
        return 0;
    }
    for (i = 0; i < ARRAYSIZE(Commands); ++i)
        if (!_wcsicmp(Commands[i].verb, argv[1]))
            break;
    if (i == ARRAYSIZE(Commands))
    {
        int result = LeCommand(argc, argv, address);
        return result == 2 ? Usage() : result;
    }
    if (argc != Commands[i].argc)
        return Usage();
    action = Commands[i].action;
    request.Address = address;
    request.ServiceClass = Commands[i].service;
    if (!RadioRequest(IOCTL_BTHMINI_GET_RFCOMM_PORT, &request, sizeof(request), &number))
    {
        fprintf(stderr, "No paired radio resolved RFCOMM service 0x%04x.\n", Commands[i].service);
        return 1;
    }
    if (action == SERIAL)
    {
        printf("COM%lu\n", number);
        return 0;
    }
    stream.context = OpenPort(number);
    if (stream.context == INVALID_HANDLE_VALUE)
    {
        fprintf(stderr, "Cannot open COM%lu (error %lu).\n", number, GetLastError());
        return 1;
    }
    if (action == SIM_STATUS)
    {
        uint8_t status;
        ok = BtSapStatus(&stream, &status);
        if (ok)
            printf("SIM reader status 0x%02x\n", status);
    }
    else if (action >= STATUS_HF)
    {
        enum BT_CALL command = action == STATUS_HF ? BT_STATUS : action == ANSWER ? BT_ANSWER :
                               action == HANGUP ? BT_HANGUP : BT_BUTTON;
        ok = BtCall(&stream, Commands[i].service, command, Report);
    }
    else
    {
        OBEX s;
        ok = ObexConnect(&s, &stream, Commands[i].service);
        if (ok)
        {
            ok = Transfer(&s, action, argc == 5 ? argv[3] : NULL, argv[argc - 1]);
            if (ok)
                ObexDisconnect(&s);
        }
        if (!ok)
            fprintf(stderr, "OBEX operation failed (last response 0x%02x).\n", s.response);
    }
    CloseHandle(stream.context);
    return ok ? 0 : 1;
}
