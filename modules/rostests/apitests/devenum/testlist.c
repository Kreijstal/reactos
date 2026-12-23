/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for devenum.dll and the devices it lists
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#define STANDALONE
#include <apitest.h>

extern void func_VideoCapture(void);

const struct test winetest_testlist[] =
{
    { "VideoCapture", func_VideoCapture },

    { 0, 0 }
};
