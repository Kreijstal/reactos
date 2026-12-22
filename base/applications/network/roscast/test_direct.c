/* SPDX-License-Identifier: GPL-3.0-or-later
 * Local Windows named-pipe test. This does not open a WLAN adapter.
 */
#include "screen.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static HANDLE control, monitor;
static char iface[64];
static int mode;

int CastCanceled(void)
{
    return 0;
}

static void Send(HANDLE h, const char *reply)
{
    DWORD n;
    assert(WriteFile(h, reply, (DWORD)strlen(reply), &n, NULL) && n == strlen(reply));
}

static void Expect(HANDLE h, const char *command, const char *reply)
{
    DWORD n;
    char data[256];
    assert(ReadFile(h, data, sizeof(data), &n, NULL));
    assert(n == strlen(command) && !memcmp(data, command, n));
    Send(h, reply);
}

static DWORD WINAPI Supplicant(void *unused)
{
    (void)unused;
    assert(ConnectNamedPipe(control, NULL) || GetLastError() == ERROR_PIPE_CONNECTED);
    Expect(control, "PING", "PONG\n");
    if (mode == 3)
    {
        Expect(control, "P2P_GROUP_REMOVE p2p-test-0", "OK\n");
        return 0;
    }
    if (mode == 7)
    {
        Expect(control, "WPS_PBC", "OK\n");
        return 0;
    }
    assert(ConnectNamedPipe(monitor, NULL) || GetLastError() == ERROR_PIPE_CONNECTED);
    Expect(monitor, "ATTACH", "OK\n");
    Expect(control, "SET wifi_display 1", "OK\n");
    Expect(control, mode == 1 || mode == 8 ? "WFD_SUBELEM_SET 0 000600111c440032" :
                                "WFD_SUBELEM_SET 0 000600101c440032", "OK\n");
    if (mode == 8)
    {
        Expect(control, "P2P_LISTEN 60", "OK\n");
        Send(monitor, "<3>P2P-GO-NEG-REQUEST 02:aa:bb:cc:dd:33 dev_passwd_id=4 go_intent=7");
        Send(monitor, "<3>P2P-GO-NEG-REQUEST 02:aa:bb:cc:dd:22 dev_passwd_id=1 go_intent=7");
        Send(monitor, "<3>P2P-GO-NEG-REQUEST 02:aa:bb:cc:dd:22 dev_passwd_id=4 go_intent=7");
        Expect(control, "P2P_CONNECT 02:aa:bb:cc:dd:22 pbc go_intent=9", "OK\n");
    }
    else if (mode == 2 || mode == 5 || mode == 6)
    {
        Expect(control, "P2P_FIND 8", "OK\n");
        Send(monitor, "<3>P2P-DEVICE-FOUND a p2p_dev_addr=02:aa:bb:cc:dd:11 group_capab=0x0 wfd_dev_info=0x00101c440032");
        Send(monitor, "<3>P2P-DEVICE-FOUND b p2p_dev_addr=02:aa:bb:cc:dd:22 name='fake group_capab=0x0 wfd_dev_info=0x00111c440032 ' group_capab=0x0");
        Send(monitor, mode == 6 ?
            "<3>P2P-DEVICE-FOUND b p2p_dev_addr=02:aa:bb:cc:dd:22 group_capab=0x1 wfd_dev_info=0x00111c440032" :
            "<3>P2P-DEVICE-FOUND b p2p_dev_addr=02:aa:bb:cc:dd:22 group_capab=0x0 wfd_dev_info=0x00111c440032");
        if (mode == 5)
        {
            Send(monitor, "<3>P2P-FIND-STOPPED");
            return 0;
        }
        Expect(control, "P2P_STOP_FIND", "OK\n");
        Expect(control, mode == 6 ? "P2P_CONNECT 02:aa:bb:cc:dd:22 pbc join" :
                                   "P2P_CONNECT 02:aa:bb:cc:dd:22 pbc go_intent=7", "OK\n");
    }
    else
        Expect(control, "P2P_GROUP_ADD", mode == 4 ? "FAIL\n" : "OK\n");
    if (mode == 6)
        Send(monitor, "<3>P2P-GROUP-STARTED test client ssid=\"DIRECT-xx\" freq=2437");
    else if (mode != 4)
        Send(monitor, "<3>P2P-GROUP-STARTED p2p-test-0 GO ssid=\"DIRECT-zz\" freq=2412 passphrase=\"must-never-be-printed\"");
    return 0;
}

int main(void)
{
    char path[128];
    static const char *ops[] = {"direct-create", "direct-sink", "direct-connect",
                                "direct-remove", "direct-create", "direct-find",
                                "direct-connect", "direct-pair", "direct-listen"};
    assert(CastDirect("direct-create", "..\\invalid", NULL) == -1);
    assert(CastDirect("direct-remove", "test", "*") == -1);
    assert(CastDirect("direct-connect", "test", "ff:ff:ff:ff:ff:ff") == -1);
    assert(CastDirect("direct-start", "other", NULL) == -1);
    assert(CastDirect("direct-stop", "other", NULL) == -1);
    for (mode = 0; mode < (int)ARRAYSIZE(ops); ++mode)
    {
        HANDLE thread;
        sprintf(iface, "cast-test-%lu-%d", GetCurrentProcessId(), mode);
        sprintf(path, "\\\\.\\pipe\\WpaSupplicant-%s", iface);
        control = CreateNamedPipeA(path, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE, 2, 4096, 4096, 1000, NULL);
        monitor = CreateNamedPipeA(path, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE,
            2, 4096, 4096, 1000, NULL);
        assert(control != INVALID_HANDLE_VALUE && monitor != INVALID_HANDLE_VALUE);
        thread = CreateThread(NULL, 0, Supplicant, NULL, 0, NULL);
        assert(thread);
        assert(CastDirect(ops[mode], iface, (mode == 2 || mode == 6 || mode == 8) ? "02:aa:bb:cc:dd:22" :
                          mode == 3 ? "p2p-test-0" : NULL) == (mode != 4));
        assert(WaitForSingleObject(thread, 3000) == WAIT_OBJECT_0);
        CloseHandle(thread);
        CloseHandle(control);
        CloseHandle(monitor);
    }
    puts("PASS Wi-Fi Direct named pipe commands, events and refusal");
    return 0;
}
