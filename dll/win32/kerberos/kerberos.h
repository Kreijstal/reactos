/*
 * PROJECT:     ReactOS Kerberos security package
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Common header
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#pragma once

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <winreg.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#define NTOS_MODE_USER
#include <ndk/kefuncs.h>
#include <ndk/rtlfuncs.h>
#include <rpc.h>
#define SECURITY_WIN32
#include <sspi.h>
#include <ntsecapi.h>
#include <ntsecpkg.h>

#include <wine/list.h>
#include <wine/debug.h>

#include "unixlib.h"

#ifndef SEC_E_ETYPE_NOT_SUPP
#define SEC_E_ETYPE_NOT_SUPP _HRESULT_TYPEDEF_(0x80090341)
#endif

/* lsapkg.c */
extern LSA_SECPKG_FUNCTION_TABLE KerbLocalLsaFunctions;
