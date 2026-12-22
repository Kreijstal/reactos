/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     rtw88's out-of-line Linux primitives, built for rtlwifi
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The sk_buffs, clock, sleeps and completion waits are rtw88's
 * (../../rtw88/rtw88/rtw_compat.c); built here through rtl_compat.h so
 * that they log with this driver's prefix.
 */

#include "rtl_compat.h"
#include "../../rtw88/rtw88/rtw_compat.c"
