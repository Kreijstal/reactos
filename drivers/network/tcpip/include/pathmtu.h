/*
 * PROJECT:     ReactOS TCP/IP protocol driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Path MTU discovery (RFC 1191)
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

/* The smallest path MTU learned from an ICMP message: Windows does not go
 * below 576 (its MinMtu) */
#define PATH_MTU_MINIMUM 576

/* A path MTU learned is forgotten 10 minutes after it was lowered: the path
 * may have got wider (RFC 1191 section 6.3) */
#define PATH_MTU_AGING_SECONDS (10 * 60)

/* EnablePMTUDiscovery, 1 by default */
extern BOOLEAN IPPathMtuDiscovery;

VOID
PathMtuStartup(VOID);

VOID
PathMtuTimeout(VOID);

ULONG
PathMtuGet(
    _In_ IPv4_RAW_ADDRESS Destination,
    _In_ ULONG InterfaceMtu);

BOOLEAN
PathMtuLower(
    _In_ IPv4_RAW_ADDRESS Destination,
    _In_ ULONG Mtu);

/* EOF */
