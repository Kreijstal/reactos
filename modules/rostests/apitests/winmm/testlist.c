/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for winmm.dll
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#define STANDALONE
#include <apitest.h>

extern void func_waveOutVolume(void);

const struct test winetest_testlist[] =
{
    { "waveOutVolume", func_waveOutVolume },

    { 0, 0 }
};
