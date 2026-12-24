/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test declarations for the security of files
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#pragma once

/* What the driver completes a query with, chosen by the length of the buffer */
static const struct
{
    NTSTATUS Status;
    BOOLEAN Pending;
} SecurityCases[] =
{
    { STATUS_SUCCESS, FALSE },
    { STATUS_BUFFER_OVERFLOW, FALSE },
    { STATUS_BUFFER_TOO_SMALL, FALSE },
    { STATUS_ACCESS_DENIED, FALSE },
    { STATUS_SUCCESS, TRUE },
    { STATUS_BUFFER_OVERFLOW, TRUE },
    { STATUS_ACCESS_DENIED, TRUE },
};

/* The length that the driver reports */
#define SECURITY_LENGTH 0x54
