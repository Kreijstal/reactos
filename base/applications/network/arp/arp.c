/*
 *  ReactOS Win32 Applications
 *  Copyright (C) 2005 ReactOS Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS arp utility
 * FILE:        base/applications/network/arp/arp.c
 * PURPOSE:     view and manipulate the ARP cache
 * PROGRAMMERS: Ged Murphy (gedmurphy@gmail.com)
 * REVISIONS:
 *   GM 27/06/05 Created
 *
 */

#define WIN32_NO_STATUS
#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <tchar.h>
#define _INC_WINDOWS
#include <winsock2.h>
#include <iphlpapi.h>

#include <arp_msg.h>

/*
 * Globals
 */
const char SEPARATOR = '-';
int _CRT_glob = 0; // stop * from listing dir files in arp -d *

/*
 * function declarations
 */
DWORD DoFormatMessage(DWORD ErrorCode);
DWORD PrintEntries(PMIB_IPNETROW pIpAddRow);
DWORD DisplayArpEntries(PTCHAR pszInetAddr, PTCHAR pszIfAddr);
DWORD Addhost(PTCHAR pszInetAddr, PTCHAR pszEthAddr, PTCHAR pszIfAddr);
DWORD Deletehost(PTCHAR pszInetAddr, PTCHAR pszIfAddr);
VOID Usage(VOID);

/*
 * convert error code into meaningful message
 */
DWORD DoFormatMessage(DWORD ErrorCode)
{
    LPTSTR lpMsgBuf;
    DWORD RetVal;

    if (ErrorCode != ERROR_SUCCESS)
    {
        RetVal = FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                               FORMAT_MESSAGE_FROM_SYSTEM |
                               FORMAT_MESSAGE_IGNORE_INSERTS,
                               NULL,
                               ErrorCode,
                               MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), /* Default language */
                               (LPTSTR) &lpMsgBuf,
                               0,
                               NULL );

        if (RetVal != 0)
        {
            _tprintf(_T("%s"), lpMsgBuf);
            LocalFree(lpMsgBuf);
            /* return number of TCHAR's stored in output buffer
             * excluding '\0' - as FormatMessage does*/
            return RetVal;
        }
    }
    return 0;
}

VOID
PrintMessage(
    DWORD dwMessage)
{
    LPTSTR lpMsgBuf;
    DWORD RetVal;

    RetVal = FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                           FORMAT_MESSAGE_FROM_HMODULE |
                           FORMAT_MESSAGE_IGNORE_INSERTS,
                           GetModuleHandleW(NULL),
                           dwMessage,
                           LANG_USER_DEFAULT,
                           (LPTSTR)&lpMsgBuf,
                           0,
                           NULL);
    if (RetVal != 0)
    {
        _tprintf(_T("%s"), lpMsgBuf);
        LocalFree(lpMsgBuf);
    }
}

VOID
PrintMessageV(
    DWORD dwMessage,
    ...)
{
    LPTSTR lpMsgBuf;
    va_list args = NULL;
    DWORD RetVal;

    va_start(args, dwMessage);

    RetVal = FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_HMODULE,
                           GetModuleHandleW(NULL),
                           dwMessage,
                           LANG_USER_DEFAULT,
                           (LPTSTR)&lpMsgBuf,
                           0,
                           &args);
    va_end(args);

    if (RetVal != 0)
    {
        _tprintf(_T("%s"), lpMsgBuf);
        LocalFree(lpMsgBuf);
    }
}

/*
 *
 * Takes an ARP entry and prints the IP address,
 * the MAC address and the entry type to screen
 *
 */
DWORD PrintEntries(PMIB_IPNETROW pIpAddRow)
{
    IN_ADDR inaddr;
    TCHAR cMacAddr[20];

    /* print IP addresses */
    inaddr.S_un.S_addr = pIpAddRow->dwAddr;
    _tprintf(_T("  %-22s"), inet_ntoa(inaddr));

    /* print MAC address */
    _stprintf(cMacAddr, _T("%02x-%02x-%02x-%02x-%02x-%02x"),
        pIpAddRow->bPhysAddr[0],
        pIpAddRow->bPhysAddr[1],
        pIpAddRow->bPhysAddr[2],
        pIpAddRow->bPhysAddr[3],
        pIpAddRow->bPhysAddr[4],
        pIpAddRow->bPhysAddr[5]);
    _tprintf(_T("%-22s"), cMacAddr);

    /* print cache type */
    switch (pIpAddRow->dwType)
    {
        case MIB_IPNET_TYPE_DYNAMIC:
            PrintMessage(MSG_ARP_DYNAMIC);
            break;

        case MIB_IPNET_TYPE_STATIC:
            PrintMessage(MSG_ARP_STATIC);
            break;

        case MIB_IPNET_TYPE_INVALID:
            PrintMessage(MSG_ARP_INVALID);
            break;

        case MIB_IPNET_TYPE_OTHER:
            PrintMessage(MSG_ARP_OTHER);
            break;
    }
    _putts(_T(""));
    return NO_ERROR;
}

/*
 * Retrieve the ARP entries of all interfaces. The table is empty if there are none.
 */
static DWORD GetArpTable(PMIB_IPNETTABLE *ppIpNetTable)
{
    PMIB_IPNETTABLE pIpNetTable = NULL;
    ULONG Size = sizeof(MIB_IPNETTABLE);
    DWORD dwError;

    do
    {
        if (pIpNetTable != NULL)
            HeapFree(GetProcessHeap(), 0, pIpNetTable);

        pIpNetTable = (PMIB_IPNETTABLE)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
        if (pIpNetTable == NULL)
        {
            PrintMessage(MSG_ARP_NO_MEMORY);
            return ERROR_NOT_ENOUGH_MEMORY;
        }

        /* The table can grow between two calls */
        dwError = GetIpNetTable(pIpNetTable, &Size, TRUE);
    } while (dwError == ERROR_INSUFFICIENT_BUFFER);

    if (dwError == ERROR_NO_DATA)
    {
        pIpNetTable->dwNumEntries = 0;
        dwError = NO_ERROR;
    }

    if (dwError != NO_ERROR)
    {
        _tprintf(_T("GetIpNetTable failed: %lu\n"), dwError);
        DoFormatMessage(dwError);
        HeapFree(GetProcessHeap(), 0, pIpNetTable);
        return dwError;
    }

    *ppIpNetTable = pIpNetTable;
    return NO_ERROR;
}

/*
 * Retrieve the addresses of the interfaces.
 */
static DWORD GetInterfaceTable(PMIB_IPADDRTABLE *ppIpAddrTable)
{
    PMIB_IPADDRTABLE pIpAddrTable = NULL;
    ULONG Size = sizeof(MIB_IPADDRTABLE);
    DWORD dwError;

    do
    {
        if (pIpAddrTable != NULL)
            HeapFree(GetProcessHeap(), 0, pIpAddrTable);

        pIpAddrTable = (PMIB_IPADDRTABLE)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
        if (pIpAddrTable == NULL)
        {
            PrintMessage(MSG_ARP_NO_MEMORY);
            return ERROR_NOT_ENOUGH_MEMORY;
        }

        dwError = GetIpAddrTable(pIpAddrTable, &Size, TRUE);
    } while (dwError == ERROR_INSUFFICIENT_BUFFER);

    if (dwError != NO_ERROR)
    {
        _tprintf(_T("GetIpAddrTable failed: %lu\n"), dwError);
        DoFormatMessage(dwError);
        HeapFree(GetProcessHeap(), 0, pIpAddrTable);
        return dwError;
    }

    *ppIpAddrTable = pIpAddrTable;
    return NO_ERROR;
}

/*
 * Find the interface with the address pszIfAddr. Without one, take the first
 * interface whose network dwIpAddr is in.
 */
static DWORD FindInterface(PTCHAR pszIfAddr, DWORD dwIpAddr, PDWORD pdwIndex)
{
    PMIB_IPADDRTABLE pIpAddrTable;
    PMIB_IPADDRROW pRow;
    DWORD dwIfAddr = 0;
    DWORD dwError;
    DWORD i;

    if (pszIfAddr)
    {
        dwIfAddr = inet_addr(pszIfAddr);
        if (dwIfAddr == INADDR_NONE)
        {
            PrintMessageV(MSG_ARP_BAD_IP_ADDRESS, pszIfAddr);
            return ERROR_INVALID_PARAMETER;
        }
    }

    dwError = GetInterfaceTable(&pIpAddrTable);
    if (dwError != NO_ERROR)
        return dwError;

    dwError = ERROR_NETWORK_UNREACHABLE;
    for (i = 0; i < pIpAddrTable->dwNumEntries; i++)
    {
        pRow = &pIpAddrTable->table[i];

        /* An interface without an address is in no network */
        if (pRow->dwAddr == 0)
            continue;

        if (pszIfAddr ? (pRow->dwAddr == dwIfAddr)
                      : (((pRow->dwAddr ^ dwIpAddr) & pRow->dwMask) == 0))
        {
            *pdwIndex = pRow->dwIndex;
            dwError = NO_ERROR;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, pIpAddrTable);

    if (dwError != NO_ERROR)
        DoFormatMessage(dwError);

    return dwError;
}

/*
 *
 * Takes optional parameters of an internet address and interface address.
 * Retrieve all entries in the ARP cache. If an internet address is
 * specified, display the ARP entry relating to that address. If an
 * interface address is specified, display all entries relating to
 * that interface.
 *
 */
DWORD DisplayArpEntries(PTCHAR pszInetAddr, PTCHAR pszIfAddr)
{
    PMIB_IPNETTABLE pIpNetTable = NULL;
    PMIB_IPADDRTABLE pIpAddrTable = NULL;
    PMIB_IPNETROW pRow;
    DWORD dwIpAddr = 0, dwIfIndex = 0, dwIndex;
    DWORD i, j, k;
    BOOL bFound = FALSE;
    struct in_addr inaddr;
    DWORD dwError;

    if (pszInetAddr)
    {
        dwIpAddr = inet_addr(pszInetAddr);
        if (dwIpAddr == INADDR_NONE)
        {
            PrintMessageV(MSG_ARP_BAD_IP_ADDRESS, pszInetAddr);
            return ERROR_INVALID_PARAMETER;
        }
    }

    if (pszIfAddr)
    {
        dwError = FindInterface(pszIfAddr, 0, &dwIfIndex);
        if (dwError != NO_ERROR)
            return dwError;
    }

    dwError = GetArpTable(&pIpNetTable);
    if (dwError != NO_ERROR)
        goto cleanup;

    dwError = GetInterfaceTable(&pIpAddrTable);
    if (dwError != NO_ERROR)
        goto cleanup;

    /* Drop the entries nobody asked for */
    for (i = 0, k = 0; i < pIpNetTable->dwNumEntries; i++)
    {
        pRow = &pIpNetTable->table[i];
        if ((!pszInetAddr || pRow->dwAddr == dwIpAddr) &&
            (!pszIfAddr || pRow->dwIndex == dwIfIndex))
        {
            pIpNetTable->table[k++] = *pRow;
        }
    }
    pIpNetTable->dwNumEntries = k;

    /* The table is not sorted by interface: print a block for each one,
     * where its first entry is */
    for (i = 0; i < pIpNetTable->dwNumEntries; i++)
    {
        dwIndex = pIpNetTable->table[i].dwIndex;
        for (j = 0; j < i; j++)
        {
            if (pIpNetTable->table[j].dwIndex == dwIndex)
                break;
        }
        if (j < i)
            continue;

        inaddr.s_addr = 0;
        for (k = 0; k < pIpAddrTable->dwNumEntries; k++)
        {
            if (pIpAddrTable->table[k].dwIndex == dwIndex)
            {
                inaddr.s_addr = pIpAddrTable->table[k].dwAddr;
                break;
            }
        }

        /* print header, including interface IP address and index number */
        PrintMessageV(MSG_ARP_INTERFACE, inet_ntoa(inaddr), dwIndex);

        for (j = i; j < pIpNetTable->dwNumEntries; j++)
        {
            if (pIpNetTable->table[j].dwIndex == dwIndex)
                PrintEntries(&pIpNetTable->table[j]);
        }
        bFound = TRUE;
    }

    if (!bFound)
        PrintMessage(MSG_ARP_NO_ENTRIES);

cleanup:
    if (pIpNetTable != NULL)
        HeapFree(GetProcessHeap(), 0, pIpNetTable);
    if (pIpAddrTable != NULL)
        HeapFree(GetProcessHeap(), 0, pIpAddrTable);

    return dwError;
}

/*
 *
 * Takes an internet address, a MAC address and an optional interface
 * address as arguments and checks their validity.
 * Fill out an MIB_IPNETROW structure and insert the data into the
 * ARP cache as a static entry.
 *
 */
DWORD Addhost(PTCHAR pszInetAddr, PTCHAR pszEthAddr, PTCHAR pszIfAddr)
{
    PMIB_IPNETROW pAddHost = NULL;
    DWORD dwIpAddr = 0;
    INT i, val, c;
    DWORD dwError = NO_ERROR;

    /* error checking */

    /* check IP address */
    if (pszInetAddr == NULL)
    {
        Usage();
        return ERROR_INVALID_PARAMETER;
    }

    dwIpAddr = inet_addr(pszInetAddr);
    if (dwIpAddr == INADDR_NONE)
    {
        PrintMessageV(MSG_ARP_BAD_IP_ADDRESS, pszInetAddr);
        return ERROR_INVALID_PARAMETER;
    }

    /* check MAC address */
    if (strlen(pszEthAddr) != 17)
    {
        PrintMessageV(MSG_ARP_BAD_ARGUMENT, pszEthAddr);
        return ERROR_INVALID_PARAMETER;
    }

    for (i = 0; i < 17; i++)
    {
        if (pszEthAddr[i] == SEPARATOR)
            continue;

        if (!isxdigit(pszEthAddr[i]))
        {
            PrintMessageV(MSG_ARP_BAD_ARGUMENT, pszEthAddr);
            return ERROR_INVALID_PARAMETER;
        }
    }

    /* reserve memory on heap and zero */
    pAddHost = (PMIB_IPNETROW)HeapAlloc(GetProcessHeap(), 0, sizeof(MIB_IPNETROW));
    if (pAddHost == NULL)
    {
        PrintMessage(MSG_ARP_NO_MEMORY);
        dwError = ERROR_NOT_ENOUGH_MEMORY;
        goto cleanup;
    }

    ZeroMemory(pAddHost, sizeof(MIB_IPNETROW));

    /* The entry applies to the interface that reaches the address */
    dwError = FindInterface(pszIfAddr, dwIpAddr, &pAddHost->dwIndex);
    if (dwError != NO_ERROR)
        goto cleanup;

    /* Set MAC address to 6 bytes (typical) */
    pAddHost->dwPhysAddrLen = 6;


    /* Encode bPhysAddr into correct byte array */
    for (i = 0; i < 6; i++)
    {
        val = 0;
        c = toupper(pszEthAddr[i * 3]);
        c = c - (isdigit(c) ? '0' : ('A' - 10));
        val += c;
        val = (val << 4);
        c = toupper(pszEthAddr[i * 3 + 1]);
        c = c - (isdigit(c) ? '0' : ('A' - 10));
        val += c;
        pAddHost->bPhysAddr[i] = (BYTE)val;
    }

    /* copy converted IP address */
    pAddHost->dwAddr = dwIpAddr;


    /* set type to static */
    pAddHost->dwType = MIB_IPNET_TYPE_STATIC;


    /* Add the ARP entry */
    dwError = SetIpNetEntry(pAddHost);
    if (dwError != NO_ERROR)
    {
        DoFormatMessage(dwError);
        goto cleanup;
    }

cleanup:
    if (pAddHost != NULL)
        HeapFree(GetProcessHeap(), 0, pAddHost);

    return dwError;
}

/*
 *
 * Takes an internet address and an optional interface address as
 * arguments and checks their validity.
 * Add the interface number and IP to an MIB_IPNETROW structure
 * and remove the entry from the ARP cache.
 *
 */
DWORD Deletehost(PTCHAR pszInetAddr, PTCHAR pszIfAddr)
{
    PMIB_IPADDRTABLE pIpAddrTable;
    MIB_IPNETROW DelHost;
    DWORD dwIpAddr = 0;
    DWORD dwError, dwFlushError;
    BOOL bFlushTable;
    DWORD i;

    /* error checking */

    /* check IP address */
    if (pszInetAddr == NULL)
    {
        Usage();
        return ERROR_INVALID_PARAMETER;
    }

    /* if wildcard is given, delete all hosts */
    bFlushTable = (strncmp(pszInetAddr, "*", 1) == 0);
    if (!bFlushTable)
    {
        dwIpAddr = inet_addr(pszInetAddr);
        if (dwIpAddr == INADDR_NONE)
        {
            PrintMessageV(MSG_ARP_BAD_IP_ADDRESS, pszInetAddr);
            return ERROR_INVALID_PARAMETER;
        }
    }

    if (bFlushTable && !pszIfAddr)
    {
        /* The hosts of every interface */
        dwError = GetInterfaceTable(&pIpAddrTable);
        if (dwError != NO_ERROR)
            return dwError;

        for (i = 0; i < pIpAddrTable->dwNumEntries; i++)
        {
            /* The loopback interface has no ARP table */
            if ((pIpAddrTable->table[i].dwAddr & 0xFF) == 127)
                continue;

            dwFlushError = FlushIpNetTable(pIpAddrTable->table[i].dwIndex);
            if (dwFlushError != NO_ERROR)
                dwError = dwFlushError;
        }
        HeapFree(GetProcessHeap(), 0, pIpAddrTable);
    }
    else
    {
        ZeroMemory(&DelHost, sizeof(DelHost));
        DelHost.dwAddr = dwIpAddr;

        /* The entry applies to the interface that reaches the address */
        dwError = FindInterface(pszIfAddr, dwIpAddr, &DelHost.dwIndex);
        if (dwError != NO_ERROR)
            return dwError;

        if (bFlushTable)
            dwError = FlushIpNetTable(DelHost.dwIndex);
        else
            dwError = DeleteIpNetEntry(&DelHost);
    }

    if (dwError != NO_ERROR)
        DoFormatMessage(dwError);

    return dwError;
}

/*
 *
 * print program usage to screen
 *
 */
VOID Usage(VOID)
{
    PrintMessage(MSG_ARP_SYNTAX);
}

/*
 *
 * Program entry.
 * Parse command line and call the required function
 *
 */
INT main(int argc, char* argv[])
{
    DWORD dwError = NO_ERROR;

    if ((argc < 2) || (argc > 5))
    {
       Usage();
       return EXIT_FAILURE;
    }

    if (argv[1][0] != '-')
    {
        Usage();
        return EXIT_SUCCESS;
    }

    switch (argv[1][1])
    {
        case 'a': /* fall through */
        case 'g':
            if (argc == 2)
                dwError = DisplayArpEntries(NULL, NULL);
            else if (argc == 3)
                dwError = DisplayArpEntries(argv[2], NULL);
            else if ((argc == 4) && ((strcmp(argv[2], "-N")) == 0))
                dwError = DisplayArpEntries(NULL, argv[3]);
            else if ((argc == 5) && ((strcmp(argv[3], "-N")) == 0))
                dwError = DisplayArpEntries(argv[2], argv[4]);
            else
            {
                Usage();
                dwError = ERROR_INVALID_PARAMETER;
            }
            break;

        case 'd':
            if (argc == 3)
                dwError = Deletehost(argv[2], NULL);
            else if (argc == 4)
                dwError = Deletehost(argv[2], argv[3]);
            else
            {
                Usage();
                dwError = ERROR_INVALID_PARAMETER;
            }
            break;

        case 's':
            if (argc == 4)
                dwError = Addhost(argv[2], argv[3], NULL);
            else if (argc == 5)
                dwError = Addhost(argv[2], argv[3], argv[4]);
            else
            {
                Usage();
                dwError = ERROR_INVALID_PARAMETER;
            }
            break;

        default:
            Usage();
            dwError = ERROR_INVALID_PARAMETER;
            break;
    }

    return (dwError == NO_ERROR) ? EXIT_SUCCESS : EXIT_FAILURE;
}
