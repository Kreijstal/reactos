// Copyright (C) Microsoft Corporation. All rights reserved.
#include "precompiled.hpp"
#include <ExecutionContextPoll.h>
#include "HistogramHub.h"
#include "ExecutionContextStatistics.hpp"

static Statistics::Hub *ecStatistics = nullptr;

// KLoaderReferenceModule serializes first use and teardown under its
// guarded mutex. Execution contexts hold a reference for their lifetime.
PAGED
NTSTATUS
InitializeGlobalEcStatistic()
{
    PAGED_CODE();
    if (!ecStatistics)
        ecStatistics = new(std::nothrow) Statistics::Hub {};
    return ecStatistics ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

NONPAGED
Statistics::Hub&
GetGlobalEcStatistics()
{
    NT_FRE_ASSERT(ecStatistics != nullptr);
    return *ecStatistics;
}

PAGED
void
FreeGlobalEcStatistics()
{
    if (ecStatistics == nullptr)
    {
        return;
    }

    ecStatistics->~Hub();
    ExFreePool(ecStatistics);
    ecStatistics = nullptr;
}
