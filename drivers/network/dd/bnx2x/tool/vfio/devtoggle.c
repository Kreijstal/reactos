/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Guest test tool: disables and enables the adapter, so that
 *              the driver unloads the chip, is halted, and loads it again
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Usage: devtoggle [seconds]   (time to stay disabled, default 5)
 * Build: x86_64-w64-mingw32-gcc -O2 -o devtoggle.exe devtoggle.c -lsetupapi -lcfgmgr32
 */

#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static BOOL
Change(HDEVINFO Set, SP_DEVINFO_DATA *Dev, DWORD State)
{
    SP_PROPCHANGE_PARAMS Params;

    memset(&Params, 0, sizeof(Params));
    Params.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
    Params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
    Params.StateChange = State;
    Params.Scope = DICS_FLAG_GLOBAL;
    if (!SetupDiSetClassInstallParamsA(Set, Dev, &Params.ClassInstallHeader, sizeof(Params)))
        return FALSE;
    return SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, Set, Dev);
}

int
main(int argc, char **argv)
{
    DWORD Seconds = argc > 1 ? (DWORD)atoi(argv[1]) : 5;
    HDEVINFO Set;
    SP_DEVINFO_DATA Dev;
    char Ids[1024];
    DWORD i;
    int Found = 0;

    Set = SetupDiGetClassDevsA(NULL, "PCI", NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (Set == INVALID_HANDLE_VALUE) {
        printf("devtoggle: SetupDiGetClassDevs failed, %lu\n", GetLastError());
        return 1;
    }
    for (i = 0; Dev.cbSize = sizeof(Dev), SetupDiEnumDeviceInfo(Set, i, &Dev); i++) {
        memset(Ids, 0, sizeof(Ids));
        if (!SetupDiGetDeviceRegistryPropertyA(Set, &Dev, SPDRP_HARDWAREID, NULL,
                                               (BYTE *)Ids, sizeof(Ids) - 2, NULL))
            continue;
        if (!strstr(Ids, "VEN_14E4&DEV_168E"))
            continue;
        Found = 1;
        printf("devtoggle: %s: disabling\n", Ids);
        fflush(stdout);
        if (!Change(Set, &Dev, DICS_DISABLE)) {
            char Id[512];
            DEVINST Inst;
            CONFIGRET Cr;

            /* Without the class installer: the configuration manager */
            printf("devtoggle: DIF_PROPERTYCHANGE failed, %lu; using CM_Disable_DevNode\n", GetLastError());
            if (!SetupDiGetDeviceInstanceIdA(Set, &Dev, Id, sizeof(Id), NULL) ||
                (Cr = CM_Locate_DevNodeA(&Inst, Id, CM_LOCATE_DEVNODE_NORMAL)) != CR_SUCCESS) {
                printf("devtoggle: cannot find the device node\n");
                break;
            }
            Cr = CM_Disable_DevNode(Inst, 0);
            printf("devtoggle: CM_Disable_DevNode: %lu\n", Cr);
            fflush(stdout);
            Sleep(Seconds * 1000);
            Cr = CM_Enable_DevNode(Inst, 0);
            printf("devtoggle: CM_Enable_DevNode: %lu\n", Cr);
        } else {
            printf("devtoggle: disabled\n");
            fflush(stdout);
            Sleep(Seconds * 1000);
            if (!Change(Set, &Dev, DICS_ENABLE))
                printf("devtoggle: enable failed, %lu\n", GetLastError());
            else
                printf("devtoggle: enabled\n");
        }
        fflush(stdout);
    }
    if (!Found)
        printf("devtoggle: no BCM57810 found\n");
    SetupDiDestroyDeviceInfoList(Set);
    return Found ? 0 : 1;
}
