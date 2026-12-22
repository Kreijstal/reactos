/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for waveOutSetVolume / waveOutGetVolume and the mixer volume control
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <mmsystem.h>

/* the hardware quantizes the level to its amplifier steps */
#define VOLUME_TOLERANCE 0x800

static BOOL
VolumeChannelMatches(WORD Expected, WORD Actual)
{
    return abs((int)Expected - (int)Actual) <= VOLUME_TOLERANCE;
}

static void
TestWaveOutVolumeRoundTrip(UINT DeviceId)
{
    static const DWORD Volumes[] =
    {
        0xFFFFFFFF, /* both channels at full scale */
        0x4000C000, /* left louder than right */
        0xC0004000, /* right louder than left */
        0x0000FFFF, /* left only */
        0xFFFF0000, /* right only */
        0x80008000,
        0x00000000,
    };
    WAVEFORMATEX Format = { WAVE_FORMAT_PCM, 2, 44100, 44100 * 4, 4, 16, 0 };
    HWAVEOUT WaveOut;
    DWORD Initial, Volume;
    MMRESULT Result;
    UINT i;

    Result = waveOutOpen(&WaveOut, DeviceId, &Format, 0, 0, CALLBACK_NULL);
    if (Result != MMSYSERR_NOERROR)
    {
        skip("waveOutOpen(%u) failed with %u\n", DeviceId, Result);
        return;
    }

    Initial = 0xDEADBEEF;
    Result = waveOutGetVolume(WaveOut, &Initial);
    ok_int(Result, MMSYSERR_NOERROR);
    ok(Initial != 0xDEADBEEF, "Initial volume was not returned\n");

    for (i = 0; i < _countof(Volumes); i++)
    {
        Result = waveOutSetVolume(WaveOut, Volumes[i]);
        if (Result == MMSYSERR_NOTSUPPORTED)
        {
            skip("Device %u has no volume control\n", DeviceId);
            waveOutClose(WaveOut);
            return;
        }
        ok_int(Result, MMSYSERR_NOERROR);

        Volume = 0xDEADBEEF;
        Result = waveOutGetVolume(WaveOut, &Volume);
        ok_int(Result, MMSYSERR_NOERROR);
        ok(VolumeChannelMatches(LOWORD(Volumes[i]), LOWORD(Volume)),
           "Device %u: set 0x%08lx, left channel read back as 0x%04x\n",
           DeviceId, Volumes[i], LOWORD(Volume));
        ok(VolumeChannelMatches(HIWORD(Volumes[i]), HIWORD(Volume)),
           "Device %u: set 0x%08lx, right channel read back as 0x%04x\n",
           DeviceId, Volumes[i], HIWORD(Volume));
    }

    /* the setting persists across opens */
    Result = waveOutSetVolume(WaveOut, 0x4000C000);
    ok_int(Result, MMSYSERR_NOERROR);
    waveOutClose(WaveOut);

    Result = waveOutOpen(&WaveOut, DeviceId, &Format, 0, 0, CALLBACK_NULL);
    ok_int(Result, MMSYSERR_NOERROR);
    if (Result == MMSYSERR_NOERROR)
    {
        Volume = 0xDEADBEEF;
        Result = waveOutGetVolume(WaveOut, &Volume);
        ok_int(Result, MMSYSERR_NOERROR);
        ok(VolumeChannelMatches(0xC000, LOWORD(Volume)) && VolumeChannelMatches(0x4000, HIWORD(Volume)),
           "Device %u: volume after reopen is 0x%08lx\n", DeviceId, Volume);

        /* restore the volume the device had */
        waveOutSetVolume(WaveOut, Initial);
        waveOutClose(WaveOut);
    }
}

static void
TestMixerVolumeBounds(UINT MixerId)
{
    MIXERLINEW Line;
    MIXERCONTROLW Control;
    MIXERLINECONTROLSW LineControls;
    MIXERCONTROLDETAILS Details;
    MIXERCONTROLDETAILS_UNSIGNED Values[8];
    MMRESULT Result;
    DWORD Channel;

    ZeroMemory(&Line, sizeof(Line));
    Line.cbStruct = sizeof(Line);
    Line.dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
    Result = mixerGetLineInfoW((HMIXEROBJ)(UINT_PTR)MixerId, &Line,
                               MIXER_OBJECTF_MIXER | MIXER_GETLINEINFOF_COMPONENTTYPE);
    if (Result != MMSYSERR_NOERROR)
    {
        skip("Mixer %u has no speakers line\n", MixerId);
        return;
    }

    ZeroMemory(&Control, sizeof(Control));
    Control.cbStruct = sizeof(Control);
    LineControls.cbStruct = sizeof(LineControls);
    LineControls.dwLineID = Line.dwLineID;
    LineControls.dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
    LineControls.cControls = 1;
    LineControls.cbmxctrl = sizeof(Control);
    LineControls.pamxctrl = &Control;
    Result = mixerGetLineControlsW((HMIXEROBJ)(UINT_PTR)MixerId, &LineControls,
                                   MIXER_OBJECTF_MIXER | MIXER_GETLINECONTROLSF_ONEBYTYPE);
    if (Result != MMSYSERR_NOERROR)
    {
        skip("Mixer %u speakers line has no volume control\n", MixerId);
        return;
    }

    if (Line.cChannels == 0 || Line.cChannels > _countof(Values))
    {
        skip("Mixer %u speakers line has %lu channels\n", MixerId, Line.cChannels);
        return;
    }

    Details.cbStruct = sizeof(Details);
    Details.dwControlID = Control.dwControlID;
    Details.cChannels = Line.cChannels;
    Details.cMultipleItems = 0;
    Details.cbDetails = sizeof(MIXERCONTROLDETAILS_UNSIGNED);
    Details.paDetails = Values;

    /* full scale must read back as the control maximum, not beyond it */
    for (Channel = 0; Channel < Line.cChannels; Channel++)
        Values[Channel].dwValue = Control.Bounds.dwMaximum;
    Result = mixerSetControlDetails((HMIXEROBJ)(UINT_PTR)MixerId, &Details,
                                    MIXER_OBJECTF_MIXER | MIXER_SETCONTROLDETAILSF_VALUE);
    ok_int(Result, MMSYSERR_NOERROR);

    for (Channel = 0; Channel < Line.cChannels; Channel++)
        Values[Channel].dwValue = 0xDEADBEEF;
    Result = mixerGetControlDetailsW((HMIXEROBJ)(UINT_PTR)MixerId, &Details,
                                     MIXER_OBJECTF_MIXER | MIXER_GETCONTROLDETAILSF_VALUE);
    ok_int(Result, MMSYSERR_NOERROR);
    for (Channel = 0; Channel < Line.cChannels; Channel++)
    {
        ok(Values[Channel].dwValue >= Control.Bounds.dwMinimum &&
           Values[Channel].dwValue <= Control.Bounds.dwMaximum,
           "Mixer %u channel %lu: value 0x%lx outside 0x%lx..0x%lx\n", MixerId, Channel,
           Values[Channel].dwValue, Control.Bounds.dwMinimum, Control.Bounds.dwMaximum);
        ok(Values[Channel].dwValue + VOLUME_TOLERANCE >= Control.Bounds.dwMaximum,
           "Mixer %u channel %lu: full scale read back as 0x%lx\n", MixerId, Channel,
           Values[Channel].dwValue);
    }

    /* the minimum must read back as the control minimum */
    for (Channel = 0; Channel < Line.cChannels; Channel++)
        Values[Channel].dwValue = Control.Bounds.dwMinimum;
    Result = mixerSetControlDetails((HMIXEROBJ)(UINT_PTR)MixerId, &Details,
                                    MIXER_OBJECTF_MIXER | MIXER_SETCONTROLDETAILSF_VALUE);
    ok_int(Result, MMSYSERR_NOERROR);
    Result = mixerGetControlDetailsW((HMIXEROBJ)(UINT_PTR)MixerId, &Details,
                                     MIXER_OBJECTF_MIXER | MIXER_GETCONTROLDETAILSF_VALUE);
    ok_int(Result, MMSYSERR_NOERROR);
    for (Channel = 0; Channel < Line.cChannels; Channel++)
    {
        ok(Values[Channel].dwValue <= Control.Bounds.dwMinimum + VOLUME_TOLERANCE,
           "Mixer %u channel %lu: minimum read back as 0x%lx\n", MixerId, Channel,
           Values[Channel].dwValue);
    }

    /* leave the line at full volume */
    for (Channel = 0; Channel < Line.cChannels; Channel++)
        Values[Channel].dwValue = Control.Bounds.dwMaximum;
    mixerSetControlDetails((HMIXEROBJ)(UINT_PTR)MixerId, &Details,
                           MIXER_OBJECTF_MIXER | MIXER_SETCONTROLDETAILSF_VALUE);
}

START_TEST(waveOutVolume)
{
    UINT Count, i;

    Count = waveOutGetNumDevs();
    if (Count == 0)
    {
        skip("No waveform-audio output devices\n");
        return;
    }

    for (i = 0; i < Count; i++)
    {
        WAVEOUTCAPSW Caps;
        MMRESULT Result;

        /* Like Windows' wdmaud, every device says it has volume control, per channel */
        Result = waveOutGetDevCapsW(i, &Caps, sizeof(Caps));
        ok_int(Result, MMSYSERR_NOERROR);
        if (Result == MMSYSERR_NOERROR)
        {
            ok((Caps.dwSupport & (WAVECAPS_VOLUME | WAVECAPS_LRVOLUME)) == (WAVECAPS_VOLUME | WAVECAPS_LRVOLUME),
               "Device %u dwSupport is 0x%lx\n", i, Caps.dwSupport);
            ok(Caps.dwSupport & WAVECAPS_SAMPLEACCURATE, "Device %u dwSupport is 0x%lx\n", i, Caps.dwSupport);
        }

        TestWaveOutVolumeRoundTrip(i);
    }

    Count = mixerGetNumDevs();
    for (i = 0; i < Count; i++)
        TestMixerVolumeBounds(i);
}
