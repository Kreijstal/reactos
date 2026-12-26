/*
 * PROJECT:     ReactOS Generic CPU Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Performance state policy: which state the processors run in
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 *
 * Kept free of I/O and kernel calls so acpi_apitest can drive it with known
 * loads and temperatures (modules/rostests/apitests/acpi/Processr_Policy.c).
 */

#pragma once

/* One sample every 200 ms */
#define PROCESSOR_SAMPLE_INTERVAL_MS 200

/* Load, in percent of one processor */
#define PROCESSOR_BUSY_UP_PERCENT    75
#define PROCESSOR_BUSY_DOWN_PERCENT  35
#define PROCESSOR_DOWN_SAMPLES       5  /* 1 s per slower state */

/* Temperature, in degrees below the one the processor throttles itself at */
#define PROCESSOR_HOT_MARGIN         12 /* slower, one state at a time */
#define PROCESSOR_CRITICAL_MARGIN    5  /* slowest state at once */
#define PROCESSOR_COOL_MARGIN        18 /* faster again, one state at a time */
#define PROCESSOR_HOT_SAMPLES        5  /* 1 s */
#define PROCESSOR_COOL_SAMPLES       25 /* 5 s */

/* The temperature could not be read */
#define PROCESSOR_TEMPERATURE_UNKNOWN (-1000)

typedef struct _PROCESSOR_PERF_POLICY
{
    ULONG StateCount;           /* state 0 is the fastest */
    ULONG PlatformLimit;        /* fastest state that the platform permits */
    ULONG ThermalLimit;         /* fastest state that the temperature permits */
    LONG ThrottleTemperature;   /* the processor throttles itself, degrees Celsius */
    BOOLEAN HasSensor;          /* there is a temperature sensor to obey */
    BOOLEAN NeedsSensor;        /* not safe above the slowest state without one */
    ULONG CurrentState;
    ULONG IdleSamples;
    ULONG HotSamples;
    ULONG CoolSamples;
} PROCESSOR_PERF_POLICY, *PPROCESSOR_PERF_POLICY;

/* Starts with the slowest state */
static
VOID
ProcessorPolicyInit(
    _Out_ PPROCESSOR_PERF_POLICY Policy,
    _In_ ULONG StateCount,
    _In_ ULONG PlatformLimit,
    _In_ BOOLEAN HasSensor,
    _In_ LONG ThrottleTemperature,
    _In_ BOOLEAN NeedsSensor)
{
    RtlZeroMemory(Policy, sizeof(*Policy));
    Policy->StateCount = StateCount;
    Policy->PlatformLimit = min(PlatformLimit, StateCount - 1);
    Policy->HasSensor = HasSensor;
    Policy->ThrottleTemperature = ThrottleTemperature;
    Policy->NeedsSensor = NeedsSensor;
    Policy->CurrentState = StateCount - 1;
    if (HasSensor || NeedsSensor)
        Policy->ThermalLimit = StateCount - 1;
}

static
VOID
ProcessorPolicyUpdateThermal(
    _Inout_ PPROCESSOR_PERF_POLICY Policy,
    _In_ LONG Temperature)
{
    ULONG Slowest = Policy->StateCount - 1;

    if (!Policy->HasSensor && !Policy->NeedsSensor)
        return;

    if (!Policy->HasSensor || Temperature == PROCESSOR_TEMPERATURE_UNKNOWN ||
        Temperature >= Policy->ThrottleTemperature - PROCESSOR_CRITICAL_MARGIN)
    {
        Policy->ThermalLimit = Slowest;
        Policy->HotSamples = 0;
        Policy->CoolSamples = 0;
    }
    else if (Temperature >= Policy->ThrottleTemperature - PROCESSOR_HOT_MARGIN)
    {
        /*
         * The first hot sample counts at once, and from the state in use: the
         * limit may be faster than that one.
         */
        Policy->CoolSamples = 0;
        if (Policy->HotSamples == 0)
            Policy->ThermalLimit = min(max(Policy->ThermalLimit, Policy->CurrentState) + 1, Slowest);
        if (++Policy->HotSamples >= PROCESSOR_HOT_SAMPLES)
            Policy->HotSamples = 0;
    }
    else
    {
        Policy->HotSamples = 0;
        if (Temperature >= Policy->ThrottleTemperature - PROCESSOR_COOL_MARGIN)
        {
            Policy->CoolSamples = 0;
        }
        else if (Policy->ThermalLimit != 0 && ++Policy->CoolSamples >= PROCESSOR_COOL_SAMPLES)
        {
            Policy->CoolSamples = 0;
            Policy->ThermalLimit--;
        }
    }
}

/*
 * One sample. Busy is the load of all processors together, in percent of one
 * processor: a single busy thread that moves from processor to processor makes
 * 100 this way, while none of them is ever busy on its own.
 *
 * Returns the state that all processors are to run in.
 */
static
ULONG
ProcessorPolicyUpdate(
    _Inout_ PPROCESSOR_PERF_POLICY Policy,
    _In_ ULONG Busy,
    _In_ LONG Temperature)
{
    ULONG State = Policy->CurrentState;

    ProcessorPolicyUpdateThermal(Policy, Temperature);

    if (Busy > PROCESSOR_BUSY_DOWN_PERCENT)
    {
        Policy->IdleSamples = 0;
        if (Busy >= PROCESSOR_BUSY_UP_PERCENT)
            State = 0;
    }
    else if (++Policy->IdleSamples >= PROCESSOR_DOWN_SAMPLES)
    {
        Policy->IdleSamples = 0;
        State++;
    }

    State = max(State, Policy->PlatformLimit);
    State = max(State, Policy->ThermalLimit);
    State = min(State, Policy->StateCount - 1);
    Policy->CurrentState = State;
    return State;
}
