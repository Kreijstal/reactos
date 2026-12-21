/* SPDX-License-Identifier: GPL-3.0-or-later
 * The Windows wpa_supplicant control interface uses message-mode named
 * pipes. Keep event delivery separate from synchronous command replies.
 */
#include "screen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Interface(const char *s)
{
    size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.{}");
    return n && n < 128 && !s[n] && strcmp(s, ".") && strcmp(s, "..");
}

static int Device(const char *s)
{
    unsigned i;
    if (strlen(s) != 17 || !strcmp(s, "00:00:00:00:00:00"))
        return 0;
    for (i = 0; i < 17; ++i)
        if (i % 3 == 2 ? s[i] != ':' : !strchr("0123456789ABCDEFabcdef", s[i]))
            return 0;
    return !(strtoul(s, NULL, 16) & 1);
}

static HANDLE OpenControl(const char *iface)
{
    char path[160];
    DWORD mode = PIPE_READMODE_MESSAGE;
    HANDLE h;
    _snprintf(path, sizeof(path), "\\\\.\\pipe\\WpaSupplicant-%s", iface);
    if (!WaitNamedPipeA(path, 1500))
        return INVALID_HANDLE_VALUE;
    h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                    SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (h != INVALID_HANDLE_VALUE && !SetNamedPipeHandleState(h, &mode, NULL, NULL))
    {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

static int Message(HANDLE h, char *message, DWORD size, DWORD wait)
{
    DWORD start = GetTickCount(), length;
    while (GetTickCount() - start < wait)
    {
        if (!PeekNamedPipe(h, NULL, 0, NULL, &length, NULL))
            return -1;
        if (length)
        {
            if (!ReadFile(h, message, size - 1, &length, NULL) || !length ||
                memchr(message, 0, length))
                return -1;
            message[length] = 0;
            message[strcspn(message, "\r\n")] = 0;
            return 1;
        }
        Sleep(25);
    }
    return 0;
}

static int Request(HANDLE h, const char *command)
{
    DWORD written, size = (DWORD)strlen(command);
    char reply[64];
    return WriteFile(h, command, size, &written, NULL) && written == size &&
           Message(h, reply, sizeof(reply), 3000) == 1 &&
           !strcmp(reply, !strcmp(command, "PING") ? "PONG" : "OK");
}

/* Only start the optional installed helper on explicit request. This
 * takes the radio away from normal WLAN scans until direct-stop. */
static int StartRadio(void)
{
    char dir[MAX_PATH], exe[MAX_PATH], line[MAX_PATH * 2 + 64];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD start, len = GetSystemDirectoryA(dir, sizeof(dir));
    int ready = 0;
    HANDLE h = OpenControl("ar9485");
    if (h != INVALID_HANDLE_VALUE)
    {
        ready = Request(h, "PING");
        CloseHandle(h);
        return ready;
    }
    if (!len || len + sizeof("\\ar9485wpa.exe") > sizeof(exe))
        return 0;
    memcpy(exe, dir, len);
    strcpy(exe + len, "\\ar9485wpa.exe");
    sprintf(line, "\"%s\" -Dar9485 -iar9485 -c\"%s\\ar9485.conf\" -qq", exe, dir);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessA(exe, line, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, dir, &si, &pi))
    {
        printf("Cannot start the AR9485 supplicant (error %lu). Check the image includes ar9485wpa.exe.\n",
               GetLastError());
        return 0;
    }
    CloseHandle(pi.hThread);
    start = GetTickCount();
    while (GetTickCount() - start < 12000 && WaitForSingleObject(pi.hProcess, 100) == WAIT_TIMEOUT)
    {
        h = OpenControl("ar9485");
        if (h == INVALID_HANDLE_VALUE)
            continue;
        ready = Request(h, "PING");
        CloseHandle(h);
        break;
    }
    CloseHandle(pi.hProcess);
    if (!ready)
        puts("Direct did not start. Run as administrator with the AR9485 disconnected from its access point.");
    return ready;
}

/* Only use the device address and WFD device info. The friendly name
 * may contain arbitrary user-controlled text. */
static int Receiver(const char *event, char *address, int *owner)
{
    const char *device = strstr(event, " p2p_dev_addr=");
    const char *endName = strrchr(event, '\'');
    const char *group = strstr(endName ? endName : event, " group_capab="), *info;
    char *end;
    char hex[5] = {0};
    unsigned flags;
    if (!device || !group || device >= group)
        return 0;
    *owner = !!(strtoul(group + strlen(" group_capab="), &end, 0) & 1);
    if (end == group + strlen(" group_capab=") || strncmp(end, " wfd_dev_info=0x", 16))
        return 0;
    device += strlen(" p2p_dev_addr=");
    info = end + strlen(" wfd_dev_info=0x");
    if (strcspn(device, " ") != 17 || strspn(info, "0123456789abcdefABCDEF") != 12 ||
        (info[12] && info[12] != ' '))
        return 0;
    memcpy(hex, info, 4);
    flags = strtoul(hex, NULL, 16);
    if ((flags & 0x30) != 0x10 || !(flags & 1))
        return 0;
    memcpy(address, device, 17);
    address[17] = 0;
    return Device(address);
}

int CastDirect(const char *operation, const char *iface, const char *arg)
{
    HANDLE control, monitor = INVALID_HANDLE_VALUE;
    int find = !strcmp(operation, "direct-find"), join = !strcmp(operation, "direct-connect");
    int remove = !strcmp(operation, "direct-remove"), sink = !strcmp(operation, "direct-sink");
    int pair = !strcmp(operation, "direct-pair"), listen = !strcmp(operation, "direct-listen");
    int stop = !strcmp(operation, "direct-stop") && !strcmp(iface, "ar9485");
    int ok = 0, searching = 0, connecting = 0;
    char event[4096], cmd[160], seen[32][18];
    unsigned count = 0;
    DWORD start, wait;
    if (!strcmp(operation, "direct-start") && !strcmp(iface, "ar9485") && !arg)
        return StartRadio();
    if ((!find && !join && !remove && !sink && !pair && !listen && !stop &&
         strcmp(operation, "direct-create")) ||
        !Interface(iface) || (remove ? !arg || !Interface(arg) : (join || listen) ? !arg || !Device(arg) : !!arg))
        return -1;
    control = OpenControl(iface);
    if (control == INVALID_HANDLE_VALUE)
    {
        puts("Wi-Fi Direct needs a P2P-capable wpa_supplicant control pipe for this interface.");
        return 0;
    }
    if (!Request(control, "PING"))
        goto out;
    if (stop)
    {
        ok = Request(control, "TERMINATE");
        goto out;
    }
    if (pair)
    {
        ok = Request(control, "WPS_PBC");
        if (ok)
            puts("Push-button pairing enabled. Connect from the peer within two minutes.");
        goto out;
    }
    if (remove)
    {
        _snprintf(cmd, sizeof(cmd), "P2P_GROUP_REMOVE %s", arg);
        ok = Request(control, cmd);
        goto out;
    }
    monitor = OpenControl(iface);
    if (monitor == INVALID_HANDLE_VALUE || !Request(monitor, "ATTACH") ||
        !Request(control, "SET wifi_display 1") ||
        !Request(control, (sink || listen) ? "WFD_SUBELEM_SET 0 000600111c440032" :
                                "WFD_SUBELEM_SET 0 000600101c440032"))
        goto out;
    if (find || join)
    {
        if (!Request(control, "P2P_FIND 8"))
            goto out;
        searching = 1;
    }
    else if (listen)
    {
        if (!Request(control, "P2P_LISTEN 60"))
            goto out;
    }
    else if (!Request(control, "P2P_GROUP_ADD"))
        goto out;
    start = GetTickCount();
    wait = searching ? 9000 : listen ? 60000 : 30000;
    while (!CastCanceled() && GetTickCount() - start < wait)
    {
        char *p = event, *space, address[18];
        int owner;
        int n = Message(monitor, event, sizeof(event), 250);
        if (n < 0)
            goto out;
        if (!n)
            continue;
        if (p[0] == '<' && p[1] >= '0' && p[1] <= '9' && p[2] == '>')
            p += 3;
        if (listen && !connecting && !strncmp(p, "P2P-GO-NEG-REQUEST ", 19) &&
            !_strnicmp(p + 19, arg, 17) && !strncmp(p + 36, " dev_passwd_id=4 ", 17))
        {
            _snprintf(cmd, sizeof(cmd), "P2P_CONNECT %s pbc go_intent=9", arg);
            if (!Request(control, cmd))
                goto out;
            connecting = 1;
            start = GetTickCount();
        }
        else if (searching && !strncmp(p, "P2P-DEVICE-FOUND ", 17) && Receiver(p, address, &owner))
        {
            unsigned i;
            for (i = 0; i < count; ++i)
                if (!_stricmp(address, seen[i]))
                    break;
            if (i == count && count < ARRAYSIZE(seen))
            {
                strcpy(seen[count++], address);
                printf("Available Wi-Fi Display receiver %s\n", address);
            }
            if (join && !_stricmp(address, arg))
            {
                if (!Request(control, "P2P_STOP_FIND"))
                    goto out;
                searching = 0;
                _snprintf(cmd, sizeof(cmd), "P2P_CONNECT %s pbc %s", address,
                          owner ? "join" : "go_intent=7");
                if (!Request(control, cmd))
                    goto out;
                connecting = 1;
                wait = 60000;
                start = GetTickCount();
            }
        }
        else if (searching && !strncmp(p, "P2P-FIND-STOPPED", 16))
        {
            searching = 0;
            break;
        }
        else if (!searching && (!listen || connecting) && !strncmp(p, "P2P-GROUP-STARTED ", 18))
        {
            /* The remainder may include the group passphrase. */
            p += 18;
            space = strchr(p, ' ');
            if (!space)
                goto out;
            *space++ = 0;
            if (!Interface(p) || (strncmp(space, "GO ", 3) && (!(join || listen) || strncmp(space, "client ", 7))))
                goto out;
            printf("Wi-Fi Direct group %s started as %s.\n", p, *space == 'G' ? "owner" : "client");
            ok = 1;
            goto out;
        }
        else if (!strncmp(p, "P2P-GROUP-FORMATION-FAILURE", 27) || !strncmp(p, "P2P-GO-NEG-FAILURE", 18))
            goto out;
    }
    ok = find && count;
out:
    SecureZeroMemory(event, sizeof(event));
    if (searching || (listen && !connecting))
        Request(control, "P2P_STOP_FIND");
    if (connecting && !ok)
        Request(control, "P2P_CANCEL");
    if (monitor != INVALID_HANDLE_VALUE)
        CloseHandle(monitor);
    CloseHandle(control);
    if (!ok)
        puts("Wi-Fi Direct operation failed or timed out. Check P2P and Wi-Fi Display support.");
    return ok;
}
