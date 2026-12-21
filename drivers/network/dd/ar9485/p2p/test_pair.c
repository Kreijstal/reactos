/* SPDX-License-Identifier: BSD-3-Clause
 * Run real roscast commands against two test-radio.exe instances in
 * one Windows or ReactOS session. Only the test radio is simulated.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

static HANDLE start(const char *exe, const char *args, HANDLE log)
{
    char line[256];
    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi;
    si.cb = sizeof(si);
    if (log)
    {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = si.hStdError = log;
    }
    snprintf(line, sizeof(line), "%s %s", exe, args);
    if (!CreateProcessA(exe, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
    {
        fprintf(stderr, "Cannot start %s (%lu)\n", exe, GetLastError());
        return NULL;
    }
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static void stop(HANDLE h)
{
    if (!h)
        return;
    if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT)
    {
        TerminateProcess(h, 1);
        WaitForSingleObject(h, 5000);
    }
    CloseHandle(h);
}

static int success(HANDLE h)
{
    DWORD code;
    return h && WaitForSingleObject(h, 75000) == WAIT_OBJECT_0 &&
           GetExitCodeProcess(h, &code) && code == 0;
}

static int command(const char *args)
{
    HANDLE h = start(".\\roscast.exe", args, NULL);
    int ok = success(h);
    if (!ok)
        fprintf(stderr, "Failed command %s\n", args);
    stop(h);
    return ok;
}

static int verified(HANDLE pipe, const char *addr, int owner)
{
    char buf[1024];
    DWORD size, read;
    if (!PeekNamedPipe(pipe, NULL, 0, NULL, &size, NULL) || !size ||
        size >= sizeof(buf) || !ReadFile(pipe, buf, size, &read, NULL))
        return 0;
    buf[read] = 0;
    return strstr(buf, "TEST: authorized with CCMP PTK and GTK") && strstr(buf, addr) &&
           (!owner || strstr(buf, "TEST: DHCP offer"));
}

static int test(int negotiate)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE tx = NULL, rx = NULL, listener = NULL;
    HANDLE r[2] = {NULL}, w[2] = {NULL};
    int i, ok = 0;
    for (i = 0; i < 2; ++i)
        if (!CreatePipe(&r[i], &w[i], &sa, 4096) ||
            !SetHandleInformation(r[i], HANDLE_FLAG_INHERIT, 0))
            goto done;
    tx = start(".\\test-radio.exe", "-itx -Dar9485 -car9485.conf -qq", w[0]);
    rx = start(".\\test-radio.exe", "-irx -Dar9485 -car9485.conf -qq", w[1]);
    if (!tx || !rx)
        goto done;
    Sleep(2000);
    if (negotiate)
    {
        listener = start(".\\roscast.exe", "direct-listen rx 02:00:00:00:00:01", NULL);
        if (!listener)
            goto done;
        Sleep(1000);
    }
    else if (!command("direct-sink rx") || !command("direct-pair rx"))
        goto done;
    if (!command("direct-connect tx 02:00:00:00:00:02") ||
        (listener && !success(listener)))
        goto done;
    Sleep(1000);
    if (!verified(r[0], "TEST: allocated 192.168.49.2", 0) ||
        !verified(r[1], "TEST: allocated 192.168.49.1", 1))
    {
        fputs("Missing port authorization or address allocation\n", stderr);
        goto done;
    }
    ok = command("direct-remove tx tx") && command("direct-remove rx rx");
done:
    stop(listener);
    stop(tx);
    stop(rx);
    for (i = 0; i < 2; ++i)
    {
        if (w[i]) CloseHandle(w[i]);
        if (r[i]) CloseHandle(r[i]);
    }
    printf("%s %s, pairing, both controlled ports, IP allocation, DHCP and removal\n",
           ok ? "PASS" : "FAIL", negotiate ? "negotiate" : "join");
    return ok;
}

int main(void)
{
    char dir[MAX_PATH], *file;
    DWORD size = GetModuleFileNameA(NULL, dir, sizeof(dir));
    if (!size || size >= sizeof(dir) || !(file = strrchr(dir, '\\')))
        return 1;
    file[1] = 0;
    if (!SetCurrentDirectoryA(dir))
        return 1;
    return !test(0) || !test(1);
}
