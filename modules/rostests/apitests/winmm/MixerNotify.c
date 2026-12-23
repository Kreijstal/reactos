/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test the change messages of mixers that are opened several times
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <winuser.h>
#include <mmsystem.h>

static HWND Window[2];
static MIXERCONTROLW Volume;

/* The first mixer that has an output volume */
static BOOL FindVolume(UINT *Mixer)
{
    MIXERLINECONTROLSW Controls;
    MIXERLINEW Line;

    for (*Mixer = 0; *Mixer < mixerGetNumDevs(); (*Mixer)++)
    {
        ZeroMemory(&Line, sizeof(Line));
        Line.cbStruct = sizeof(Line);
        Line.dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
        if (mixerGetLineInfoW((HMIXEROBJ)(UINT_PTR)*Mixer, &Line,
                              MIXER_OBJECTF_MIXER | MIXER_GETLINEINFOF_COMPONENTTYPE))
        {
            continue;
        }

        ZeroMemory(&Controls, sizeof(Controls));
        Controls.cbStruct = sizeof(Controls);
        Controls.dwLineID = Line.dwLineID;
        Controls.dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
        Controls.cControls = 1;
        Controls.cbmxctrl = sizeof(Volume);
        Controls.pamxctrl = &Volume;
        if (!mixerGetLineControlsW((HMIXEROBJ)(UINT_PTR)*Mixer, &Controls,
                                   MIXER_OBJECTF_MIXER | MIXER_GETLINECONTROLSF_ONEBYTYPE))
        {
            return TRUE;
        }
    }
    return FALSE;
}

static MMRESULT AccessVolume(HMIXER Handle, DWORD *Value, BOOL Set)
{
    MIXERCONTROLDETAILS_UNSIGNED Data;
    MIXERCONTROLDETAILS Details;
    MMRESULT Result;

    ZeroMemory(&Details, sizeof(Details));
    Details.cbStruct = sizeof(Details);
    Details.dwControlID = Volume.dwControlID;
    Details.cChannels = 1;
    Details.cbDetails = sizeof(Data);
    Details.paDetails = &Data;
    Data.dwValue = *Value;
    if (Set)
        return mixerSetControlDetails((HMIXEROBJ)Handle, &Details,
                                      MIXER_OBJECTF_HMIXER | MIXER_SETCONTROLDETAILSF_VALUE);
    Result = mixerGetControlDetailsW((HMIXEROBJ)Handle, &Details,
                                     MIXER_OBJECTF_HMIXER | MIXER_GETCONTROLDETAILSF_VALUE);
    *Value = Data.dwValue;
    return Result;
}

/* Counts the messages for this mixer, waits for the first one only if there should be one */
static int CountMessages(HWND hWnd, HMIXER Handle, BOOL Expected)
{
    DWORD Start = GetTickCount();
    int Count = 0;
    MSG Msg;

    do
    {
        while (PeekMessageW(&Msg, hWnd, MM_MIXM_CONTROL_CHANGE, MM_MIXM_CONTROL_CHANGE, PM_REMOVE))
        {
            ok(Msg.wParam == (WPARAM)Handle, "Message for the mixer %p, expected %p\n",
               (PVOID)Msg.wParam, Handle);
            if (Msg.lParam == (LPARAM)Volume.dwControlID)
                Count++;
        }
        Sleep(20);
    } while (GetTickCount() - Start < (Expected && !Count ? 3000 : 300));
    return Count;
}

static HMIXER OpenMixer(UINT Mixer, HWND hWnd)
{
    HMIXER Handle = NULL;

    ok_int(mixerOpen(&Handle, Mixer, (DWORD_PTR)hWnd, 0, CALLBACK_WINDOW), MMSYSERR_NOERROR);
    return Handle;
}

START_TEST(MixerNotify)
{
    DWORD Original, Value;
    int Count, Messages = 0;
    HMIXER First, Second;
    UINT Mixer;
    int i;

    if (!FindVolume(&Mixer))
    {
        skip("No mixer with an output volume\n");
        return;
    }

    for (i = 0; i < 2; i++)
        Window[i] = CreateWindowW(L"static", L"mixer", 0, 0, 0, 10, 10, NULL, NULL, NULL, NULL);

    /* Opened again and again */
    First = OpenMixer(Mixer, Window[0]);
    ok_int(AccessVolume(First, &Original, FALSE), MMSYSERR_NOERROR);
    for (i = 0; i < 3; i++)
    {
        Value = (i & 1) ? 0x4000 : 0x8000;
        ok_int(AccessVolume(First, &Value, TRUE), MMSYSERR_NOERROR);
        Count = CountMessages(Window[0], First, TRUE);
        ok(Count > 0, "Open %d: no message\n", i);
        if (i == 0)
            Messages = Count;
        ok(Count == Messages, "Open %d: %d messages, %d after the first open\n", i, Count, Messages);
        ok_int(mixerClose(First), MMSYSERR_NOERROR);
        First = OpenMixer(Mixer, Window[0]);
    }

    /* Opened twice at the same time: both get it */
    Second = OpenMixer(Mixer, Window[1]);
    Value = 0x4000;
    ok_int(AccessVolume(First, &Value, TRUE), MMSYSERR_NOERROR);
    ok_int(CountMessages(Window[0], First, TRUE), Messages);
    ok_int(CountMessages(Window[1], Second, TRUE), Messages);

    /* Closing one of them leaves the other alone */
    ok_int(mixerClose(First), MMSYSERR_NOERROR);
    Value = 0x8000;
    ok_int(AccessVolume(Second, &Value, TRUE), MMSYSERR_NOERROR);
    ok_int(CountMessages(Window[1], Second, TRUE), Messages);
    ok(CountMessages(Window[0], First, FALSE) == 0, "Message for a closed mixer\n");

    ok_int(AccessVolume(Second, &Original, TRUE), MMSYSERR_NOERROR);
    ok_int(mixerClose(Second), MMSYSERR_NOERROR);
    for (i = 0; i < 2; i++)
        DestroyWindow(Window[i]);
}
