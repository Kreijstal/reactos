/*
 * PROJECT:     ReactOS Universal Audio Class Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Checks and searches the descriptors of a device
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "usbaudio.h"

static
PUSB_COMMON_DESCRIPTOR
UsbAudioNextDescriptor(
    IN PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor,
    IN PVOID Descriptor)
{
    PUSB_COMMON_DESCRIPTOR Next;

    Next = (PUSB_COMMON_DESCRIPTOR)((ULONG_PTR)Descriptor + ((PUSB_COMMON_DESCRIPTOR)Descriptor)->bLength);
    if ((ULONG_PTR)Next >= (ULONG_PTR)ConfigurationDescriptor + ConfigurationDescriptor->wTotalLength)
        return NULL;

    return Next;
}

/* The next audio interface with this subclass. Start with the configuration */
PUSB_INTERFACE_DESCRIPTOR
UsbAudioNextInterface(
    IN PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor,
    IN PVOID Previous,
    IN UCHAR SubClass)
{
    PUSB_COMMON_DESCRIPTOR Descriptor = Previous;
    PUSB_INTERFACE_DESCRIPTOR Interface;

    while ((Descriptor = UsbAudioNextDescriptor(ConfigurationDescriptor, Descriptor)) != NULL)
    {
        Interface = (PUSB_INTERFACE_DESCRIPTOR)Descriptor;
        if (Descriptor->bDescriptorType == USB_INTERFACE_DESCRIPTOR_TYPE &&
            Interface->bInterfaceClass == USB_DEVICE_CLASS_AUDIO &&
            Interface->bInterfaceSubClass == SubClass)
        {
            return Interface;
        }
    }

    return NULL;
}

/* A descriptor that belongs to this interface, not to a later one */
static
PVOID
UsbAudioFindDescriptor(
    IN PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor,
    IN PUSB_INTERFACE_DESCRIPTOR Interface,
    IN UCHAR Type,
    IN UCHAR Subtype,
    IN UCHAR MinimumLength)
{
    PUSB_COMMON_DESCRIPTOR Descriptor = (PUSB_COMMON_DESCRIPTOR)Interface;

    while ((Descriptor = UsbAudioNextDescriptor(ConfigurationDescriptor, Descriptor)) != NULL &&
           Descriptor->bDescriptorType != USB_INTERFACE_DESCRIPTOR_TYPE)
    {
        if (Descriptor->bDescriptorType == Type &&
            Descriptor->bLength >= MinimumLength &&
            ((PUCHAR)Descriptor)[2] == Subtype)
        {
            return Descriptor;
        }
    }

    return NULL;
}

PUSB_AUDIO_CONTROL_INTERFACE_HEADER_DESCRIPTOR
UsbAudioGetControlHeader(
    IN PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor,
    IN PUSB_INTERFACE_DESCRIPTOR Interface)
{
    return UsbAudioFindDescriptor(ConfigurationDescriptor, Interface, USB_AUDIO_CONTROL_TERMINAL_DESCRIPTOR_TYPE, 0x01, 8);
}

/* All controls that a feature unit has on one of its channels */
UCHAR
UsbAudioGetFeatureControls(
    IN PUSB_AUDIO_CONTROL_FEATURE_UNIT_DESCRIPTOR FeatureUnit)
{
    ULONG Offset;
    UCHAR Controls = 0;

    /* the last byte of the descriptor is the name */
    for (Offset = 6; Offset + FeatureUnit->bControlSize < FeatureUnit->bLength; Offset += FeatureUnit->bControlSize)
        Controls |= ((PUCHAR)FeatureUnit)[Offset];

    return Controls;
}

static
BOOLEAN
UsbAudioCheckUnit(
    IN PUSB_COMMON_DESCRIPTOR Descriptor)
{
    PUSB_AUDIO_CONTROL_MIXER_UNIT_DESCRIPTOR MixerUnit = (PVOID)Descriptor;
    PUSB_AUDIO_CONTROL_FEATURE_UNIT_DESCRIPTOR FeatureUnit = (PVOID)Descriptor;

    if (Descriptor->bDescriptorType != USB_AUDIO_CONTROL_TERMINAL_DESCRIPTOR_TYPE || Descriptor->bLength < 4)
        return FALSE;

    switch (MixerUnit->bDescriptorSubtype)
    {
        case 0x02: /* INPUT_TERMINAL */
            return Descriptor->bLength >= sizeof(USB_AUDIO_CONTROL_INPUT_TERMINAL_DESCRIPTOR);

        case 0x03: /* OUTPUT_TERMINAL */
            return Descriptor->bLength >= sizeof(USB_AUDIO_CONTROL_OUTPUT_TERMINAL_DESCRIPTOR);

        case 0x04: /* MIXER_UNIT: a node for each input and one for the sum */
            return Descriptor->bLength >= 10 &&
                   MixerUnit->bNrInPins != 0 &&
                   MixerUnit->bNrInPins < NODE_CONTEXT_NODES &&
                   Descriptor->bLength >= 10 + MixerUnit->bNrInPins;

        case 0x05: /* SELECTOR_UNIT */
            return Descriptor->bLength >= 6 && Descriptor->bLength >= 6 + MixerUnit->bNrInPins;

        case 0x06: /* FEATURE_UNIT */
            return Descriptor->bLength >= 7 &&
                   FeatureUnit->bControlSize != 0 &&
                   Descriptor->bLength >= 7 + FeatureUnit->bControlSize;

        default:
            return TRUE;
    }
}

/* The descriptors come from the device. After this check, all of them are within
 * the configuration, and the units of the control interfaces have their full size */
BOOLEAN
UsbAudioCheckConfiguration(
    IN PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor,
    IN ULONG Length)
{
    PUSB_AUDIO_CONTROL_INTERFACE_HEADER_DESCRIPTOR Header;
    PUSB_INTERFACE_DESCRIPTOR Interface;
    PUSB_COMMON_DESCRIPTOR Descriptor;
    ULONG_PTR End = (ULONG_PTR)ConfigurationDescriptor + Length;
    ULONG_PTR Position;
    ULONG Controls = 0;

    if (Length < sizeof(USB_CONFIGURATION_DESCRIPTOR) ||
        ConfigurationDescriptor->bLength < sizeof(USB_CONFIGURATION_DESCRIPTOR) ||
        ConfigurationDescriptor->wTotalLength != Length)
    {
        return FALSE;
    }

    for (Position = (ULONG_PTR)ConfigurationDescriptor; Position < End; Position += Descriptor->bLength)
    {
        Descriptor = (PUSB_COMMON_DESCRIPTOR)Position;
        if (End - Position < 3 ||
            Descriptor->bLength < 3 ||
            Descriptor->bLength > End - Position ||
            (Descriptor->bDescriptorType == USB_INTERFACE_DESCRIPTOR_TYPE &&
             Descriptor->bLength < sizeof(USB_INTERFACE_DESCRIPTOR)) ||
            (Descriptor->bDescriptorType == USB_ENDPOINT_DESCRIPTOR_TYPE &&
             Descriptor->bLength < sizeof(USB_ENDPOINT_DESCRIPTOR)))
        {
            return FALSE;
        }
    }

    for (Interface = UsbAudioNextInterface(ConfigurationDescriptor, ConfigurationDescriptor, USB_AUDIO_SUBCLASS_CONTROL);
         Interface != NULL;
         Interface = UsbAudioNextInterface(ConfigurationDescriptor, Interface, USB_AUDIO_SUBCLASS_CONTROL))
    {
        /* version 2 of the class has other descriptors */
        Header = UsbAudioGetControlHeader(ConfigurationDescriptor, Interface);
        if (!Header ||
            Header->bcdADC >= 0x0200 ||
            Header->wTotalLength < Header->bLength ||
            Header->wTotalLength > End - (ULONG_PTR)Header)
        {
            return FALSE;
        }

        for (Position = (ULONG_PTR)Header + Header->bLength;
             Position < (ULONG_PTR)Header + Header->wTotalLength;
             Position += Descriptor->bLength)
        {
            Descriptor = (PUSB_COMMON_DESCRIPTOR)Position;
            if (Descriptor->bLength > (ULONG_PTR)Header + Header->wTotalLength - Position ||
                !UsbAudioCheckUnit(Descriptor))
            {
                return FALSE;
            }
        }
        Controls++;
    }

    return Controls != 0;
}

/* The format of a streaming interface. FALSE if it has none that this driver can
 * play or record, as the setting without bandwidth that every interface has */
BOOLEAN
UsbAudioGetStreamingFormat(
    IN PUSB_CONFIGURATION_DESCRIPTOR ConfigurationDescriptor,
    IN PUSB_INTERFACE_DESCRIPTOR Interface,
    OUT PUCHAR TerminalId,
    OUT PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR *OutFormat)
{
    PUSB_AUDIO_STREAMING_INTERFACE_DESCRIPTOR General;
    PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR Format;

    if (Interface->bNumEndpoints == 0)
        return FALSE;

    General = UsbAudioFindDescriptor(ConfigurationDescriptor, Interface, USB_AUDIO_CONTROL_TERMINAL_DESCRIPTOR_TYPE, 0x01, sizeof(*General));
    if (!General || General->wFormatTag != WAVE_FORMAT_PCM)
        return FALSE;

    Format = UsbAudioFindDescriptor(ConfigurationDescriptor, Interface, USB_AUDIO_CONTROL_TERMINAL_DESCRIPTOR_TYPE, 0x02, 8);
    if (!Format ||
        Format->bFormatType != 0x01 ||
        Format->bNrChannels == 0 ||
        Format->bSubframeSize == 0 ||
        Format->bSubframeSize > 4 ||
        Format->bBitResolution != Format->bSubframeSize * 8 ||
        /* a list of sample rates, or the lowest and the highest one */
        Format->bLength < 8 + 3 * (Format->bSamFreqType ? Format->bSamFreqType : 2))
    {
        return FALSE;
    }

    *TerminalId = General->bTerminalLink;
    *OutFormat = Format;
    return TRUE;
}

ULONG
UsbAudioGetSampleRate(
    IN PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR Format,
    IN ULONG Index)
{
    PUCHAR Rate = &Format->tSamFreq[Index * 3];

    return Rate[0] | (Rate[1] << 8) | (Rate[2] << 16);
}

BOOLEAN
UsbAudioHasSampleRate(
    IN PUSB_AUDIO_STREAMING_FORMAT_TYPE_DESCRIPTOR Format,
    IN ULONG SampleRate)
{
    ULONG Index;

    if (Format->bSamFreqType == 0)
        return SampleRate >= UsbAudioGetSampleRate(Format, 0) && SampleRate <= UsbAudioGetSampleRate(Format, 1);

    for (Index = 0; Index < Format->bSamFreqType; Index++)
    {
        if (UsbAudioGetSampleRate(Format, Index) == SampleRate)
            return TRUE;
    }

    return FALSE;
}
