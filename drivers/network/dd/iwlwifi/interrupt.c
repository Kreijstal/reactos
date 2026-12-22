/*
 * PROJECT:     ReactOS Intel Wireless (iwlwifi) Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Interrupt scaffolding.
 *
 * The device reports its causes in CSR_INT, for a line interrupt and for MSI, or
 * in the MSI-X cause registers. It has to be told which of them the bus uses
 * (IwlConfigureInterrupts), or it raises nothing.  Claim only causes asserted by
 * this device, acknowledge them immediately, and leave parsing to the DPC.
 */

#include "iwlwifi.h"

#define NDEBUG
#include <debug.h>

/* Checks if the bus driver enabled MSI-X, rather than MSI */
static BOOLEAN
IwlIsMsiXEnabled(_In_ PIWL_ADAPTER Adapter)
{
    USHORT Header, Control;
    UCHAR Offset = 0;
    ULONG Steps;

    Adapter->BusInterface.GetBusData(Adapter->BusInterface.Context, PCI_WHICHSPACE_CONFIG, &Offset,
                                     FIELD_OFFSET(PCI_COMMON_CONFIG, u.type0.CapabilitiesPtr),
                                     sizeof(Offset));
    for (Steps = 0; Steps < 48 && (Offset & ~3) >= PCI_COMMON_HDR_LENGTH; Steps++)
    {
        Offset &= ~3;
        Header = 0;
        Adapter->BusInterface.GetBusData(Adapter->BusInterface.Context, PCI_WHICHSPACE_CONFIG,
                                         &Header, Offset, sizeof(Header));
        if ((UCHAR)Header == PCI_CAPABILITY_ID_MSIX)
        {
            Control = 0;
            Adapter->BusInterface.GetBusData(Adapter->BusInterface.Context, PCI_WHICHSPACE_CONFIG,
                                             &Control, Offset + 2, sizeof(Control));
            return (Control & 0x8000) != 0;
        }
        Offset = (UCHAR)(Header >> 8);
    }
    return FALSE;
}

/**
 * @brief
 * Tells the device how it interrupts. Called with its APM up and before its
 * firmware starts, as a reset loses this.
 */
VOID
IwlConfigureInterrupts(_In_ PIWL_ADAPTER Adapter)
{
    /* The FH and HW causes, as offsets in the table of their messages */
    static const UCHAR Causes[] =
    {
        0x00, 0x01, 0x03, 0x05,             /* D2S channels, S2D, FH error */
        0x10, 0x11, 0x12, 0x13, 0x15, 0x16, /* alive, wakeup, reset, fatal, SW error, CT kill */
        0x17, 0x18, 0x29, 0x2a, 0x2b, 0x2d, 0x2e /* RF kill, periodic, SW error, SCD, TX, HW error, HAP */
    };
    ULONG i;

    /* The device ignores peripheral writes while it sleeps */
    IwlSetBit(Adapter, CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
    NdisStallExecution(2);
    for (i = 0; i < 1500; i++)
    {
        if ((IwlRead32(Adapter, CSR_GP_CNTRL) &
             (CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY |
              CSR_GP_CNTRL_REG_FLAG_GOING_TO_SLEEP)) == CSR_GP_CNTRL_REG_VAL_MAC_ACCESS_EN)
            break;
        NdisStallExecution(10);
    }

    IwlWrite32(Adapter, HBUS_TARG_PRPH_WADDR,
               ((UREG_CHICK + AX210_UMAC_PRPH_OFFSET) & 0x00ffffff) | (3UL << 24));
    IwlWrite32(Adapter, HBUS_TARG_PRPH_WDAT,
               Adapter->MsiX ? UREG_CHICK_MSIX_ENABLE : UREG_CHICK_MSI_ENABLE);
    IwlWrite32(Adapter, HBUS_TARG_PRPH_RADDR,
               ((UREG_CHICK + AX210_UMAC_PRPH_OFFSET) & 0x00ffffff) | (3UL << 24));
    DPRINT1("iwlwifi: UREG_CHICK 0x%08x after %lu polls\n",
            IwlRead32(Adapter, HBUS_TARG_PRPH_RDAT), i);
    IwlWrite32(Adapter, CSR_GP_CNTRL, IwlRead32(Adapter, CSR_GP_CNTRL) &
               ~CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
    if (!Adapter->MsiX)
        return;

    /* Everything on message 0. The causes are cleared by the ISR. */
    IwlWrite8(Adapter, CSR_MSIX_RX_IVAR_AD_REG, MSIX_NON_AUTO_CLEAR_CAUSE);
    for (i = 0; i < RTL_NUMBER_OF(Causes); i++)
        IwlWrite8(Adapter, CSR_MSIX_IVAR_AD_REG + Causes[i], MSIX_NON_AUTO_CLEAR_CAUSE);
}

VOID
IwlEnableInterrupts(_In_ PIWL_ADAPTER Adapter)
{
    if (Adapter->MsiX)
    {
        IwlWrite32(Adapter, CSR_MSIX_FH_INT_MASK_AD, ~(ULONG)IWL_MSIX_FH_CAUSES);
        IwlWrite32(Adapter, CSR_MSIX_HW_INT_MASK_AD, ~(ULONG)IWL_MSIX_HW_CAUSES);
    }
    else
    {
        IwlWrite32(Adapter, CSR_INT_MASK, IWL_CSR_CAUSES);
    }
}

NDIS_STATUS
IwlRegisterInterrupt(_In_ PIWL_ADAPTER Adapter)
{
    NDIS_MINIPORT_INTERRUPT_CHARACTERISTICS IntChars;
    NDIS_STATUS Status;

    NdisZeroMemory(&IntChars, sizeof(IntChars));
    IntChars.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_INTERRUPT;
    IntChars.Header.Revision = NDIS_MINIPORT_INTERRUPT_REVISION_1;
    IntChars.Header.Size     = sizeof(IntChars);

    IntChars.InterruptHandler        = IwlIsr;
    IntChars.InterruptDpcHandler     = IwlInterruptDpc;
    IntChars.DisableInterruptHandler = IwlDisableInterruptHandler;
    IntChars.EnableInterruptHandler  = IwlEnableInterruptHandler;
    IntChars.MsiSupported            = Adapter->HasMessageInterrupt;
    IntChars.MsiSyncWithAllMessages  = Adapter->HasMessageInterrupt;

    Status = NdisMRegisterInterruptEx(Adapter->MiniportAdapterHandle,
                                      Adapter,
                                      &IntChars,
                                      &Adapter->InterruptHandle);
    if (Status == NDIS_STATUS_SUCCESS)
    {
        Adapter->MsiX = IntChars.InterruptType == NDIS_CONNECT_MESSAGE_BASED &&
                        IwlIsMsiXEnabled(Adapter);
        DPRINT1("iwlwifi: interrupts by %s\n", Adapter->MsiX ? "MSI-X" :
                IntChars.InterruptType == NDIS_CONNECT_MESSAGE_BASED ? "MSI" : "line");
    }
    return Status;
}

VOID
IwlUnregisterInterrupt(_In_ PIWL_ADAPTER Adapter)
{
    if (Adapter->InterruptHandle != NULL)
    {
        NdisMDeregisterInterruptEx(Adapter->InterruptHandle);
        Adapter->InterruptHandle = NULL;
    }
}

BOOLEAN NTAPI
IwlIsr(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _Out_ PBOOLEAN QueueDefaultInterruptDpc,
    _Out_ PULONG TargetProcessors)
{
    PIWL_ADAPTER Adapter = (PIWL_ADAPTER)MiniportInterruptContext;
    ULONG Cause;

    *QueueDefaultInterruptDpc = FALSE;
    *TargetProcessors = 0;
    if (Adapter == NULL || Adapter->IoBase == NULL)
        return FALSE;

    if (Adapter->MsiX)
    {
        ULONG Fh = IwlRead32(Adapter, CSR_MSIX_FH_INT_CAUSES_AD) & IWL_MSIX_FH_CAUSES;
        ULONG Hw = IwlRead32(Adapter, CSR_MSIX_HW_INT_CAUSES_AD) & IWL_MSIX_HW_CAUSES;

        /* The device holds the message back until the DPC allows it again */
        IwlWrite32(Adapter, CSR_MSIX_FH_INT_CAUSES_AD, Fh);
        IwlWrite32(Adapter, CSR_MSIX_HW_INT_CAUSES_AD, Hw);
        Adapter->LastInterruptCause |= Hw;
        if ((Hw & (MSIX_HW_INT_CAUSES_REG_SW_ERR | MSIX_HW_INT_CAUSES_REG_HW_ERR)) ||
            (Fh & MSIX_FH_INT_CAUSES_FH_ERR))
        {
            InterlockedOr(&Adapter->ErrorCause,
                          (Hw & (MSIX_HW_INT_CAUSES_REG_SW_ERR | MSIX_HW_INT_CAUSES_REG_HW_ERR)) |
                          (Fh & MSIX_FH_INT_CAUSES_FH_ERR));
        }
        if (Hw & MSIX_HW_INT_CAUSES_REG_ALIVE)
            InterlockedExchange(&Adapter->FirmwareAlive, 1);
        InterlockedIncrement(&Adapter->InterruptCount);
        *QueueDefaultInterruptDpc = TRUE;
        return TRUE;
    }

    Cause = IwlRead32(Adapter, CSR_INT) & IWL_CSR_CAUSES;
    if (Cause == 0 || Cause == 0xffffffff)
        return FALSE;

    IwlWrite32(Adapter, CSR_INT, Cause);
    Adapter->LastInterruptCause |= Cause;
    if (Cause & (CSR_INT_BIT_SW_ERR | CSR_INT_BIT_HW_ERR))
        InterlockedOr(&Adapter->ErrorCause, Cause & (CSR_INT_BIT_SW_ERR | CSR_INT_BIT_HW_ERR));
    if (Cause & CSR_INT_BIT_ALIVE)
        InterlockedExchange(&Adapter->FirmwareAlive, 1);
    InterlockedIncrement(&Adapter->InterruptCount);
    *QueueDefaultInterruptDpc = TRUE;
    return TRUE;
}

/* Logs why the firmware stopped, as iwl_fw_dump_error_log() of Linux does. The
 * device is dead then: there is no recovery yet. */
static VOID
IwlReportError(_In_ PIWL_ADAPTER Adapter)
{
    ULONG Tables[2] = { Adapter->LmacErrorTable, Adapter->UmacErrorTable };
    ULONG Words[33], Table, i;

    DPRINT1("iwlwifi: the firmware or the hardware failed, cause 0x%08x\n",
            Adapter->ErrorCause);
    IwlSetBit(Adapter, CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
    NdisStallExecution(50);
    for (Table = 0; Table < RTL_NUMBER_OF(Tables); Table++)
    {
        if (Tables[Table] == 0)
            continue;
        IwlWrite32(Adapter, HBUS_TARG_MEM_RADDR, Tables[Table]);
        for (i = 0; i < RTL_NUMBER_OF(Words); i++)
            Words[i] = IwlRead32(Adapter, HBUS_TARG_MEM_RDAT);
        for (i = 0; i + 11 <= RTL_NUMBER_OF(Words); i += 11)
        {
            DPRINT1("iwlwifi: %s error log +%02lu: %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    Table ? "UMAC" : "LMAC", i, Words[i], Words[i + 1], Words[i + 2], Words[i + 3],
                    Words[i + 4], Words[i + 5], Words[i + 6], Words[i + 7], Words[i + 8],
                    Words[i + 9], Words[i + 10]);
        }
    }
}

VOID NTAPI
IwlInterruptDpc(
    _In_ NDIS_HANDLE MiniportInterruptContext,
    _In_ PVOID MiniportDpcContext,
    _In_ PVOID ReceiveThrottleParameters,
    _In_ PVOID NdisReserved2)
{
    PIWL_ADAPTER Adapter = (PIWL_ADAPTER)MiniportInterruptContext;
    UNREFERENCED_PARAMETER(MiniportDpcContext);
    UNREFERENCED_PARAMETER(ReceiveThrottleParameters);
    UNREFERENCED_PARAMETER(NdisReserved2);
    if (Adapter != NULL)
    {
        /* Before looking at the ring, so that what comes later interrupts */
        if (Adapter->MsiX)
            IwlWrite32(Adapter, CSR_MSIX_AUTOMASK_ST_AD, 1);
        if (Adapter->ErrorCause != 0 && !Adapter->ErrorReported)
        {
            Adapter->ErrorReported = TRUE;
            IwlReportError(Adapter);
        }
        if (InterlockedCompareExchange(&Adapter->DataPathReady, 0, 0))
            IwlProcessReceiveCompletions(Adapter, TRUE);
    }
}

VOID NTAPI
IwlDisableInterruptHandler(_In_ NDIS_HANDLE MiniportInterruptContext)
{
    PIWL_ADAPTER Adapter = (PIWL_ADAPTER)MiniportInterruptContext;

    if (Adapter != NULL && Adapter->IoBase != NULL)
    {
        IwlWrite32(Adapter, CSR_INT_MASK, 0);
        if (Adapter->MsiX)
        {
            IwlWrite32(Adapter, CSR_MSIX_FH_INT_MASK_AD, 0xffffffff);
            IwlWrite32(Adapter, CSR_MSIX_HW_INT_MASK_AD, 0xffffffff);
        }
    }
}

VOID NTAPI
IwlEnableInterruptHandler(_In_ NDIS_HANDLE MiniportInterruptContext)
{
    PIWL_ADAPTER Adapter = (PIWL_ADAPTER)MiniportInterruptContext;
    if (Adapter != NULL && Adapter->IoBase != NULL)
        IwlEnableInterrupts(Adapter);
}
