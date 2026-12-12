/*
 * PROJECT:     ReactOS NetAdapterCx
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Forced include filling gaps between the tree headers and upstream
 * COPYRIGHT:   Copyright 2026 Justin Miller <justin.miller@reactos.org>
 */

#pragma once

#include <ntifs.h>
#include <ntintsafe.h>
#ifndef EXTERN_C_START
#define EXTERN_C_START extern "C" {
#define EXTERN_C_END }
#endif
#include <netcxkrnl.h>

#ifdef __clang__
#undef TYPE_ALIGNMENT
#define TYPE_ALIGNMENT(T) __alignof(T)
#endif
#if defined(__clang__) && defined(_M_AMD64)
#undef PreFetchCacheLine
#define PreFetchCacheLine(Level, Address) __builtin_prefetch(Address)
#endif
