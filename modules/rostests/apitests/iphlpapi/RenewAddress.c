/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for IpReleaseAddress and IpRenewAddress
 */

#include <apitest.h>
#include <ntstatus.h>
#include <winsock2.h>
#include <iphlpapi.h>

/* Finds the adapter with this index, or any that has an address from DHCP if the index is 0 */
static
BOOL
FindDhcpAdapter(
    _Inout_ PDWORD Index,
    _Out_ PULONG Address)
{
    PIP_ADAPTER_INFO Info, Current;
    ULONG Size = 0;
    BOOL Found = FALSE;

    if (GetAdaptersInfo(NULL, &Size) != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Info = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Info)
        return FALSE;
    if (GetAdaptersInfo(Info, &Size) == NO_ERROR)
    {
        for (Current = Info; Current && !Found; Current = Current->Next)
        {
            *Address = inet_addr(Current->IpAddressList.IpAddress.String);
            if (*Index ? Current->Index == *Index : (Current->DhcpEnabled && *Address != 0))
            {
                *Index = Current->Index;
                Found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Found;
}

static
BOOL
GetAdapterMap(
    _In_ DWORD Index,
    _Out_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    PIP_INTERFACE_INFO Info;
    ULONG Size = 0;
    BOOL Found = FALSE;
    LONG i;

    if (GetInterfaceInfo(NULL, &Size) != ERROR_INSUFFICIENT_BUFFER)
        return FALSE;
    Info = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Info)
        return FALSE;
    if (GetInterfaceInfo(Info, &Size) == NO_ERROR)
    {
        for (i = 0; i < Info->NumAdapters && !Found; i++)
        {
            if (Info->Adapter[i].Index == Index)
            {
                *Adapter = Info->Adapter[i];
                Found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Found;
}

START_TEST(RenewAddress)
{
    IP_ADAPTER_INDEX_MAP Adapter;
    DWORD Index = 0, Error;
    ULONG Address, NewAddress;

    if (!FindDhcpAdapter(&Index, &Address) || !GetAdapterMap(Index, &Adapter))
    {
        skip("No adapter with an address from DHCP\n");
        return;
    }

    Error = IpReleaseAddress(&Adapter);
    ok(Error == NO_ERROR, "IpReleaseAddress returned %lu\n", Error);
    ok(FindDhcpAdapter(&Index, &NewAddress), "The adapter is gone\n");
    ok(NewAddress == 0, "Address 0x%lx after the release\n", NewAddress);

    /* There is nothing to release now. This must not harm the DHCP client */
    Error = IpReleaseAddress(&Adapter);
    ok(Error != ERROR_NOACCESS && Error != EXCEPTION_ACCESS_VIOLATION, "The DHCP client crashed\n");
    trace("The second IpReleaseAddress returned %lu\n", Error);

    /* The address is there when the function returns */
    Error = IpRenewAddress(&Adapter);
    ok(Error == NO_ERROR, "IpRenewAddress returned %lu\n", Error);
    ok(FindDhcpAdapter(&Index, &NewAddress), "The adapter is gone\n");
    ok(NewAddress != 0, "No address after IpRenewAddress\n");
    trace("Address 0x%lx, before 0x%lx\n", NewAddress, Address);

    /* Renew a lease that is still valid */
    Error = IpRenewAddress(&Adapter);
    ok(Error == NO_ERROR, "IpRenewAddress returned %lu\n", Error);
    ok(FindDhcpAdapter(&Index, &NewAddress), "The adapter is gone\n");
    ok(NewAddress != 0, "No address after the second IpRenewAddress\n");
}
