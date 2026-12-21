/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "net.h"
#include <ws2tcpip.h>
#include "mdns.h"
#include <iphlpapi.h>
#include <rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MDNS_GROUP "224.0.0.251"
#define MDNS_PORT 5353

/* Legacy one-shot DNS-SD queries originate from an ephemeral port.
 * The answer is unicast. Never project to an address from a DNS record. */
int CastDiscover(const char *match, char *address)
{
    WSADATA ws;
    SOCKET s = INVALID_SOCKET;
    struct sockaddr_in group = {0};
    MIB_IPADDRTABLE *table = NULL;
    struct { DWORD ip; char name[64]; } found[32];
    DWORD size = 0, ttl = 255, start, i, count = 0, matches = 0, enable = 1;
    uint8_t packet[MDNS_MAX];
    size_t length;
    if (WSAStartup(MAKEWORD(2, 2), &ws))
        return 0;
    if (GetIpAddrTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER ||
        !(table = malloc(size)) || GetIpAddrTable(table, &size, FALSE) != NO_ERROR)
        goto out;
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        goto out;
    group.sin_family = AF_INET;
    if (bind(s, (struct sockaddr *)&group, sizeof(group)))
        goto out;
    group.sin_port = htons(MDNS_PORT);
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&enable, sizeof(enable));
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof(ttl));
    start = GetTickCount();
    do
    {
        DWORD sent = GetTickCount();
        length = DisplayQuery(packet);
        for (i = 0; i < table->dwNumEntries; ++i)
        {
            DWORD ip = table->table[i].dwAddr;
            DWORD mask = table->table[i].dwMask;
            DWORD index = htonl(table->table[i].dwIndex);
            if (!ip || (ntohl(ip) >> 24) == 127)
                continue;
            group.sin_addr.s_addr = inet_addr(MDNS_GROUP);
            setsockopt(s, IPPROTO_IP, IP_UNICAST_IF, (char *)&index, sizeof(index));
            setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (char *)&ip, sizeof(ip));
            sendto(s, (char *)packet, (int)length, 0, (struct sockaddr *)&group, sizeof(group));
            /* ReactOS may accept membership requests without delivering
             * multicast. A second local query reaches other roscast sinks. */
            if (mask && ntohl(~mask) > 1 && (ip | ~mask) != INADDR_BROADCAST)
            {
                group.sin_addr.s_addr = ip | ~mask;
                sendto(s, (char *)packet, (int)length, 0, (struct sockaddr *)&group, sizeof(group));
            }
        }
        while (!CastCanceled() && GetTickCount() - sent < 1000)
        {
            struct sockaddr_in from;
            char name[64];
            int len = sizeof(from), n;
            struct timeval timeout = {0, 100000};
            fd_set r;
            FD_ZERO(&r);
            FD_SET(s, &r);
            n = select(0, &r, NULL, NULL, &timeout);
            if (n < 0)
                goto out;
            if (!n)
                continue;
            n = recvfrom(s, (char *)packet, sizeof(packet), 0, (struct sockaddr *)&from, &len);
            if (n < 12 || from.sin_port != group.sin_port || !DisplayName(packet, n, name) ||
                !CastInterface(from.sin_addr.s_addr))
                continue;
            for (i = 0; i < count; ++i)
                if (found[i].ip == from.sin_addr.s_addr && !_stricmp(found[i].name, name))
                    break;
            if (i != count || count == ARRAYSIZE(found))
                continue;
            found[count].ip = from.sin_addr.s_addr;
            strcpy(found[count++].name, name);
            printf("%-15s %s\n", inet_ntoa(from.sin_addr), name);
            if (match && !_stricmp(match, name))
            {
                ++matches;
                strcpy(address, inet_ntoa(from.sin_addr));
            }
        }
    } while (!CastCanceled() && GetTickCount() - start < 2800);
out:
    if (s != INVALID_SOCKET)
        closesocket(s);
    free(table);
    WSACleanup();
    if (match && matches != 1)
        puts("Select one receiver by its IPv4 address. The name was missing or ambiguous.");
    if (!match && !count)
        puts("No infrastructure receivers answered mDNS.");
    return match ? matches == 1 : count != 0;
}

static char computer[64], container[40];

SOCKET CastAdvertise(DWORD ip)
{
    struct sockaddr_in local = {0};
    struct ip_mreq membership;
    DWORD size = sizeof(computer), reuse = 1, ttl = 255;
    UUID id;
    RPC_STATUS status = UuidCreate(&id);
    SOCKET s;
    if ((status != RPC_S_OK && status != RPC_S_UUID_LOCAL_ONLY) || !GetComputerNameA(computer, &size))
        return INVALID_SOCKET;
    _snprintf(container, sizeof(container), "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
              id.Data1, id.Data2, id.Data3, id.Data4[0], id.Data4[1], id.Data4[2], id.Data4[3],
              id.Data4[4], id.Data4[5], id.Data4[6], id.Data4[7]);
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        return s;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char *)&reuse, sizeof(reuse));
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (char *)&ttl, sizeof(ttl));
    local.sin_family = AF_INET;
    local.sin_port = htons(MDNS_PORT);
    membership.imr_multiaddr.s_addr = inet_addr(MDNS_GROUP);
    membership.imr_interface.s_addr = ip;
    if (bind(s, (struct sockaddr *)&local, sizeof(local)))
    {
        closesocket(s);
        return INVALID_SOCKET;
    }
    if (setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, (char *)&membership, sizeof(membership)))
        puts("Multicast unavailable. Listening for local roscast queries.");
    printf("Advertising %s to the selected source.\n", computer);
    return s;
}

void CastAnswer(SOCKET s, DWORD peer)
{
    uint8_t packet[MDNS_MAX];
    struct sockaddr_in from;
    int size = sizeof(from), n;
    DWORD local;
    fd_set read;
    struct timeval t = {0};
    FD_ZERO(&read);
    FD_SET(s, &read);
    if (select(0, &read, NULL, NULL, &t) != 1)
        return;
    n = recvfrom(s, (char *)packet, sizeof(packet), 0, (struct sockaddr *)&from, &size);
    if (n < 12 || peer != from.sin_addr.s_addr || !DisplayQuestion(packet, n))
        return;
    local = CastInterface(peer);
    n = (int)DisplayAnswer(packet, computer, container, (uint8_t *)&local, packet[0] * 256 + packet[1]);
    if (local && n)
        sendto(s, (char *)packet, n, 0, (struct sockaddr *)&from, sizeof(from));
}
