/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for winmm.dll
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#define STANDALONE
#include <apitest.h>

extern void func_AudioClientKill(void);
extern void func_AudioEndpoints(void);
extern void func_AudioFirstOpen(void);
extern void func_AudioMixing(void);
extern void func_MixerLibrary(void);
extern void func_MixerNotify(void);
extern void func_SysAudio(void);
extern void func_UsbAudioPin(void);
extern void func_WdmaudMixer(void);
extern void func_WdmaudWrite(void);
extern void func_waveInRecord(void);
extern void func_waveOutVolume(void);

const struct test winetest_testlist[] =
{
    { "AudioClientKill", func_AudioClientKill },
    { "AudioEndpoints", func_AudioEndpoints },
    { "AudioFirstOpen", func_AudioFirstOpen },
    { "AudioMixing", func_AudioMixing },
    { "MixerLibrary", func_MixerLibrary },
    { "MixerNotify", func_MixerNotify },
    { "SysAudio", func_SysAudio },
    { "UsbAudioPin", func_UsbAudioPin },
    { "WdmaudMixer", func_WdmaudMixer },
    { "WdmaudWrite", func_WdmaudWrite },
    { "waveInRecord", func_waveInRecord },
    { "waveOutVolume", func_waveOutVolume },

    { 0, 0 }
};
