/*
 * PROJECT:     ReactOS ACPI bus driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ACPI thermal zone policy: passive cooling (the _TC1/_TC2/_TSP
 *              equation) and the _CRT critical trip
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Kept free of I/O and kernel calls so acpi_apitest can drive it with known
 * temperatures (modules/rostests/apitests/acpi/Bus_ThermalPassive.c).
 */

#pragma once

typedef struct _ACPI_THERMAL_PASSIVE_POLICY
{
    LONG Psv;               /* _PSV, deciKelvin */
    LONG Tc1;               /* _TC1 */
    LONG Tc2;               /* _TC2 */
    ULONGLONG Tsp;          /* _TSP, 100ns units */
    ULONG Steps;            /* duty cycle steps, 1 << FADT DUTY_WIDTH */
    LONG Performance;       /* percent of full clock allowed, 100 = unthrottled */
    LONG LastTemp;          /* T(n-1): the previous reading, deciKelvin, 0 = none */
    ULONGLONG NextSample;   /* interrupt time of the next evaluation */
    ULONG Duty;             /* duty value in effect, 0 = throttling off */
    BOOLEAN Engaged;
} ACPI_THERMAL_PASSIVE_POLICY, *PACPI_THERMAL_PASSIVE_POLICY;

/* AcpiThermalPassiveUpdate result flags */
#define ACPI_THERMAL_PASSIVE_ENGAGED   0x1  /* _TMP reached _PSV, cooling starts */
#define ACPI_THERMAL_PASSIVE_DUTY      0x2  /* Duty changed: program P_CNT */
#define ACPI_THERMAL_PASSIVE_RELEASED  0x4  /* back below _PSV at 100%, cooling ends */

static
VOID
AcpiThermalPassiveInit(
    _Out_ PACPI_THERMAL_PASSIVE_POLICY Policy,
    _In_ LONG Psv,
    _In_ LONG Tc1,
    _In_ LONG Tc2,
    _In_ ULONGLONG Tsp,
    _In_ ULONG Steps)
{
    RtlZeroMemory(Policy, sizeof(*Policy));
    Policy->Psv = Psv;
    Policy->Tc1 = Tc1;
    Policy->Tc2 = Tc2;
    Policy->Tsp = Tsp;
    Policy->Steps = Steps;
    Policy->Performance = 100;
}

/*
 * One reading of the zone.  Once Temp reaches _PSV the ACPI passive cooling
 * equation is evaluated immediately and then once per _TSP:
 *
 *   dP [%] = _TC1 * (Tn - Tn-1) + _TC2 * (Tn - Tt),   Tt = _PSV, in Kelvin
 *
 * Tn-1 is the reading before: on engaging, the last one below _PSV, so a
 * zone still heating up is throttled at once instead of a whole _TSP later
 * (with _TSP 10 s and _CRT one degree above _PSV, a full load is past _CRT
 * by then).
 *
 * The performance is clamped to [one duty step, 100] and rounded down to a
 * duty step, never up.  Cooling ends when the performance is back at 100%
 * and the zone is below _PSV.
 */
static
ULONG
AcpiThermalPassiveUpdate(
    _Inout_ PACPI_THERMAL_PASSIVE_POLICY Policy,
    _In_ LONG Temp,
    _In_ ULONGLONG Now)
{
    ULONG Result = 0;
    LONG Delta, Performance, Floor;
    ULONG Duty;

    if (!Policy->Engaged)
    {
        if (Temp < Policy->Psv)
        {
            Policy->LastTemp = Temp;
            return 0;
        }

        Policy->Engaged = TRUE;
        Policy->Performance = 100;
        if (!Policy->LastTemp)
            Policy->LastTemp = Temp;
        Policy->NextSample = Now;
        Result |= ACPI_THERMAL_PASSIVE_ENGAGED;
    }

    if (Now < Policy->NextSample)
        return Result;
    Policy->NextSample = Now + Policy->Tsp;

    /* deciKelvin in, percent out */
    Delta = (Policy->Tc1 * (Temp - Policy->LastTemp) +
             Policy->Tc2 * (Temp - Policy->Psv)) / 10;
    Policy->LastTemp = Temp;

    Floor = (LONG)(100 / Policy->Steps);
    Performance = Policy->Performance - Delta;
    if (Performance > 100)
        Performance = 100;
    else if (Performance < Floor)
        Performance = Floor;
    Policy->Performance = Performance;

    if (Performance == 100 && Temp < Policy->Psv)
    {
        if (Policy->Duty)
            Result |= ACPI_THERMAL_PASSIVE_DUTY;
        Policy->Duty = 0;
        Policy->Engaged = FALSE;
        return Result | ACPI_THERMAL_PASSIVE_RELEASED;
    }

    Duty = (ULONG)Performance * Policy->Steps / 100;
    if (!Duty)
        Duty = 1;
    if (Duty >= Policy->Steps)
        Duty = 0;

    if (Duty != Policy->Duty)
    {
        Policy->Duty = Duty;
        Result |= ACPI_THERMAL_PASSIVE_DUTY;
    }

    return Result;
}

/*
 * A zone is worth monitoring if it has anything the OS acts on: an active
 * trip point, passive cooling, or a critical trip. A zone with only _CRT
 * (common on desktops and in virtual machines) must still be polled, or the
 * critical shutdown never happens.
 */
static
BOOLEAN
AcpiThermalZoneMonitored(
    _In_ ULONG ActiveCount,
    _In_ BOOLEAN Passive,
    _In_ LONG Crt)
{
    return ActiveCount != 0 || Passive || Crt > 0;
}

/* AcpiThermalCriticalUpdate results */
#define ACPI_THERMAL_CRITICAL_REACHED   0x1  /* first reading at or above _CRT */
#define ACPI_THERMAL_CRITICAL_SHUTDOWN  0x2  /* second in a row: shut down now */

/*
 * _CRT: two consecutive readings at or above it start the critical shutdown,
 * so one bogus _TMP cannot power off a working machine. Count is the number
 * of consecutive readings at or above _CRT so far; Crt 0 = no _CRT.
 */
static
ULONG
AcpiThermalCriticalUpdate(
    _Inout_ PUCHAR Count,
    _In_ LONG Crt,
    _In_ LONG Temp)
{
    if (Crt <= 0 || Temp < Crt)
    {
        *Count = 0;
        return 0;
    }

    if (*Count < 2)
        (*Count)++;

    if (*Count == 1)
        return ACPI_THERMAL_CRITICAL_REACHED;

    return ACPI_THERMAL_CRITICAL_SHUTDOWN;
}
