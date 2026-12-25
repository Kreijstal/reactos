/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Guest test tool: loads a kernel driver as a demand-start service
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Usage: drvload <service name> <image path>
 *   Creates the service if it does not exist (kernel driver, demand start)
 *   and starts it. For the test protocol (../ndistest), whose DriverEntry
 *   fails on purpose once it has run, so that it can be started again.
 * Build: x86_64-w64-mingw32-gcc -O2 -o drvload.exe drvload.c -ladvapi32
 */

#include <windows.h>
#include <stdio.h>

int
main(int argc, char **argv)
{
    SC_HANDLE Manager, Service;
    DWORD Tick;

    if (argc < 3) {
        printf("usage: drvload <service name> <image path>\n");
        return 2;
    }
    Manager = OpenSCManagerA(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (Manager == NULL) {
        printf("drvload: OpenSCManager: %lu\n", GetLastError());
        return 1;
    }
    Service = OpenServiceA(Manager, argv[1], SERVICE_ALL_ACCESS);
    if (Service == NULL) {
        Service = CreateServiceA(Manager, argv[1], argv[1], SERVICE_ALL_ACCESS, SERVICE_KERNEL_DRIVER,
                                 SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, argv[2], NULL, NULL, NULL,
                                 NULL, NULL);
        if (Service == NULL) {
            printf("drvload: CreateService: %lu\n", GetLastError());
            CloseServiceHandle(Manager);
            return 1;
        }
        printf("drvload: service %s created\n", argv[1]);
    }
    Tick = GetTickCount();
    if (StartServiceA(Service, 0, NULL))
        printf("drvload: %s started, %lu ms\n", argv[1], GetTickCount() - Tick);
    else
        printf("drvload: %s: StartService: %lu, after %lu ms\n", argv[1], GetLastError(), GetTickCount() - Tick);
    CloseServiceHandle(Service);
    CloseServiceHandle(Manager);
    return 0;
}
