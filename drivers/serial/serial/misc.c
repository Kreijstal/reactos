/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         Serial port driver
 * FILE:            drivers/dd/serial/misc.c
 * PURPOSE:         Miscellaneous operations
 *
 * PROGRAMMERS:     Hervé Poussineau (hpoussin@reactos.org)
 */
/* FIXME: call IoAcquireRemoveLock/IoReleaseRemoveLock around each I/O operation */

#include "serial.h"

#include <debug.h>


NTSTATUS NTAPI
ForwardIrpAndForget(
	IN PDEVICE_OBJECT DeviceObject,
	IN PIRP Irp)
{
	PDEVICE_OBJECT LowerDevice = ((PSERIAL_DEVICE_EXTENSION)DeviceObject->DeviceExtension)->LowerDevice;

	ASSERT(LowerDevice);

	IoSkipCurrentIrpStackLocation(Irp);
	return IoCallDriver(LowerDevice, Irp);
}

typedef struct _SERIAL_IER_CONTEXT
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension;
	UCHAR Bits;
} SERIAL_IER_CONTEXT, *PSERIAL_IER_CONTEXT;

static BOOLEAN NTAPI
SerialEnableIerSynchronized(
	IN PVOID SynchronizeContext)
{
	PSERIAL_IER_CONTEXT Context = SynchronizeContext;
	PUCHAR ComPortBase = ULongToPtr(Context->DeviceExtension->BaseAddress);

	WRITE_PORT_UCHAR(SER_IER(ComPortBase),
		READ_PORT_UCHAR(SER_IER(ComPortBase)) | Context->Bits);
	return TRUE;
}

/*
 * The interrupt service routine masks the sources it hands to the DPCs;
 * IER is read-modify-written by the ISR and by the DPCs (and SerialWrite)
 * on other processors, so do it under the interrupt spin lock.
 */
static VOID
SerialEnableIer(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension,
	IN UCHAR Bits)
{
	SERIAL_IER_CONTEXT Context;

	Context.DeviceExtension = DeviceExtension;
	Context.Bits = Bits;
	if (DeviceExtension->Interrupt)
		KeSynchronizeExecution(DeviceExtension->Interrupt, SerialEnableIerSynchronized, &Context);
	else
		SerialEnableIerSynchronized(&Context);
}

static DRIVER_CANCEL SerialCancelWait;

static VOID
SerialCompleteWait(
	IN PIRP Irp,
	IN ULONG Events,
	IN NTSTATUS Status)
{
	if (NT_SUCCESS(Status))
	{
		*(PULONG)Irp->AssociatedIrp.SystemBuffer = Events;
		Irp->IoStatus.Information = sizeof(ULONG);
	}
	else
		Irp->IoStatus.Information = 0;
	Irp->IoStatus.Status = Status;
	IoCompleteRequest(Irp, IO_SERIAL_INCREMENT);
}

/* Takes the waiting IRP out, if its cancel routine does not have it. EventLock is held */
static PIRP
SerialTakeWaitIrp(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension)
{
	PIRP Irp = DeviceExtension->WaitOnMaskIrp;

	DeviceExtension->WaitOnMaskIrp = NULL;
	if (Irp && !IoSetCancelRoutine(Irp, NULL))
		Irp = NULL;
	return Irp;
}

static VOID NTAPI
SerialCancelWait(
	IN PDEVICE_OBJECT DeviceObject,
	IN PIRP Irp)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
	KIRQL Irql;

	IoReleaseCancelSpinLock(Irp->CancelIrql);

	KeAcquireSpinLock(&DeviceExtension->EventLock, &Irql);
	if (DeviceExtension->WaitOnMaskIrp == Irp)
		DeviceExtension->WaitOnMaskIrp = NULL;
	KeReleaseSpinLock(&DeviceExtension->EventLock, Irql);

	SerialCompleteWait(Irp, 0, STATUS_CANCELLED);
}

/* Reports events to the waiting IRP, or keeps them for the next one */
static VOID
SerialRaiseEvents(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension,
	IN ULONG Events)
{
	PIRP Irp = NULL;
	KIRQL Irql;

	KeAcquireSpinLock(&DeviceExtension->EventLock, &Irql);
	DeviceExtension->EventHistory |= Events & DeviceExtension->WaitMask;
	Events = DeviceExtension->EventHistory;
	if (Events)
	{
		Irp = SerialTakeWaitIrp(DeviceExtension);
		if (Irp)
			DeviceExtension->EventHistory = 0;
	}
	KeReleaseSpinLock(&DeviceExtension->EventLock, Irql);

	if (Irp)
		SerialCompleteWait(Irp, Events, STATUS_SUCCESS);
}

VOID NTAPI
SerialEventDpc(
	IN PKDPC Dpc,
	IN PVOID pDeviceExtension, // real type PSERIAL_DEVICE_EXTENSION
	IN PVOID Unused1,
	IN PVOID Unused2)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension = pDeviceExtension;

	SerialRaiseEvents(DeviceExtension, InterlockedExchange(&DeviceExtension->IsrEvents, 0));
}

/* Sets the events to wait for. A wait for the old ones ends with Status and no event */
VOID
SerialSetWaitMask(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension,
	IN ULONG WaitMask,
	IN NTSTATUS Status)
{
	PIRP Irp;
	KIRQL Irql;

	KeAcquireSpinLock(&DeviceExtension->EventLock, &Irql);
	Irp = SerialTakeWaitIrp(DeviceExtension);
	DeviceExtension->WaitMask = WaitMask;
	DeviceExtension->EventHistory = 0;
	InterlockedExchange(&DeviceExtension->IsrEvents, 0);
	KeReleaseSpinLock(&DeviceExtension->EventLock, Irql);

	if (Irp)
		SerialCompleteWait(Irp, 0, Status);
}

/* Returns STATUS_PENDING if the IRP waits; otherwise the caller completes it */
NTSTATUS
SerialWaitOnMask(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension,
	IN PIRP Irp,
	OUT PULONG Events)
{
	NTSTATUS Status;
	KIRQL Irql;

	KeAcquireSpinLock(&DeviceExtension->EventLock, &Irql);
	if (DeviceExtension->WaitMask == 0 || DeviceExtension->WaitOnMaskIrp)
	{
		/* Nothing to wait for, or somebody waits already */
		Status = STATUS_INVALID_PARAMETER;
	}
	else if (DeviceExtension->EventHistory)
	{
		*Events = DeviceExtension->EventHistory;
		DeviceExtension->EventHistory = 0;
		Status = STATUS_SUCCESS;
	}
	else
	{
		(VOID)IoSetCancelRoutine(Irp, SerialCancelWait);
		if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL))
		{
			Status = STATUS_CANCELLED;
		}
		else
		{
			IoMarkIrpPending(Irp);
			DeviceExtension->WaitOnMaskIrp = Irp;
			Status = STATUS_PENDING;
		}
	}
	KeReleaseSpinLock(&DeviceExtension->EventLock, Irql);
	return Status;
}

VOID NTAPI
SerialReceiveByte(
	IN PKDPC Dpc,
	IN PVOID pDeviceExtension, // real type PSERIAL_DEVICE_EXTENSION
	IN PVOID Unused1,
	IN PVOID Unused2)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension;
	PUCHAR ComPortBase;
	UCHAR Byte;
	KIRQL Irql;
	NTSTATUS Status;
	ULONG Before, After, Limit, Events = 0;

	DeviceExtension = (PSERIAL_DEVICE_EXTENSION)pDeviceExtension;
	ComPortBase = ULongToPtr(DeviceExtension->BaseAddress);

	KeAcquireSpinLock(&DeviceExtension->InputBufferLock, &Irql);
	Before = GetNumberOfElementsInCircularBuffer(&DeviceExtension->InputBuffer);
	while (READ_PORT_UCHAR(SER_LSR(ComPortBase)) & SR_LSR_DATA_RECEIVED)
	{
		Byte = READ_PORT_UCHAR(SER_RBR(ComPortBase));
		INFO_(SERIAL, "Byte received on COM%lu: 0x%02x\n",
			DeviceExtension->ComPort, Byte);
		Status = PushCircularBufferEntry(&DeviceExtension->InputBuffer, Byte);
		if (NT_SUCCESS(Status))
			DeviceExtension->SerialPerfStats.ReceivedCount++;
		else
			DeviceExtension->SerialPerfStats.BufferOverrunErrorCount++;
		Events |= SERIAL_EV_RXCHAR;
	}
	After = GetNumberOfElementsInCircularBuffer(&DeviceExtension->InputBuffer);
	Limit = DeviceExtension->InputBuffer.Length / 5 * 4;
	if (Before < Limit && After >= Limit)
		Events |= SERIAL_EV_RX80FULL;
	KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);

	SerialContinueReads(DeviceExtension);
	if (Events)
		SerialRaiseEvents(DeviceExtension, Events);

	/* allow new interrupts */
	SerialEnableIer(DeviceExtension, SR_IER_DATA_RECEIVED);
}

VOID NTAPI
SerialSendByte(
	IN PKDPC Dpc,
	IN PVOID pDeviceExtension, // real type PSERIAL_DEVICE_EXTENSION
	IN PVOID Unused1,
	IN PVOID Unused2)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension;
	PUCHAR ComPortBase;
	UCHAR Byte;
	KIRQL Irql;
	NTSTATUS Status;

	DeviceExtension = (PSERIAL_DEVICE_EXTENSION)pDeviceExtension;
	ComPortBase = ULongToPtr(DeviceExtension->BaseAddress);

	KeAcquireSpinLock(&DeviceExtension->OutputBufferLock, &Irql);
	while (!IsCircularBufferEmpty(&DeviceExtension->OutputBuffer)
		&& READ_PORT_UCHAR(SER_LSR(ComPortBase)) & SR_LSR_THR_EMPTY)
	{
		Status = PopCircularBufferEntry(&DeviceExtension->OutputBuffer, &Byte);
		if (!NT_SUCCESS(Status))
			break;
		WRITE_PORT_UCHAR(SER_THR(ComPortBase), Byte);
		INFO_(SERIAL, "Byte sent to COM%lu: 0x%02x\n",
			DeviceExtension->ComPort, Byte);
		DeviceExtension->SerialPerfStats.TransmittedCount++;
	}
	if (!IsCircularBufferEmpty(&DeviceExtension->OutputBuffer))
	{
		/* allow new interrupts */
		SerialEnableIer(DeviceExtension, SR_IER_THR_EMPTY);
	}
	KeReleaseSpinLock(&DeviceExtension->OutputBufferLock, Irql);
}

BOOLEAN NTAPI
SerialInterruptService(
	IN PKINTERRUPT Interrupt,
	IN OUT PVOID ServiceContext)
{
	PDEVICE_OBJECT DeviceObject;
	PSERIAL_DEVICE_EXTENSION DeviceExtension;
	PUCHAR ComPortBase;
	UCHAR Iir;
	ULONG Events = 0;
	ULONG Loops;
	BOOLEAN ret = FALSE;

	/* FIXME: sometimes, produce SERIAL_EV_RXFLAG event */

	DeviceObject = (PDEVICE_OBJECT)ServiceContext;
	DeviceExtension = (PSERIAL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
	ComPortBase = ULongToPtr(DeviceExtension->BaseAddress);

	/*
	 * The UART reports one source at a time, and its interrupt line stays
	 * asserted while any source is pending.  ISA serial interrupts are
	 * edge triggered: returning with a source still pending (say, the
	 * transmitter while the receiver was handled) leaves the line high and
	 * no interrupt ever comes again.  So service sources until none is
	 * pending (IIR bit 0 set).
	 */
	for (Loops = 0; Loops < 16; Loops++)
	{
	Iir = READ_PORT_UCHAR(SER_IIR(ComPortBase));
	if (Iir == 0xff)
		return TRUE;
	if (Iir & SR_IIR_NOT_PENDING)
		break;
	Iir &= SR_IIR_ID_MASK;

	switch (Iir)
	{
		case SR_IIR_MSR_CHANGE:
		{
			UCHAR MSR;
			TRACE_(SERIAL, "SR_IIR_MSR_CHANGE\n");

			MSR = READ_PORT_UCHAR(SER_MSR(ComPortBase));
			if (MSR & SR_MSR_CTS_CHANGED)
			{
				if (MSR & SR_MSR_CTS)
					KeInsertQueueDpc(&DeviceExtension->SendByteDpc, NULL, NULL);
				else
				{
					; /* FIXME: stop transmission */
				}
				Events |= SERIAL_EV_CTS;
			}
			if (MSR & SR_MSR_DSR_CHANGED)
			{
				if (MSR & SR_MSR_DSR)
					KeInsertQueueDpc(&DeviceExtension->ReceivedByteDpc, NULL, NULL);
				else
				{
					; /* FIXME: stop reception */
				}
				Events |= SERIAL_EV_DSR;
			}
			if (MSR & SR_MSR_RI_CHANGED)
			{
				INFO_(SERIAL, "SR_MSR_RI_CHANGED changed: now %d\n", MSR & SI_MSR_RI);
				Events |= SERIAL_EV_RING;
			}
			if (MSR & SR_MSR_DCD_CHANGED)
			{
				INFO_(SERIAL, "SR_MSR_DCD_CHANGED changed: now %d\n", MSR & SR_MSR_DCD);
				Events |= SERIAL_EV_RLSD;
			}
			ret = TRUE;
			break;
		}
		case SR_IIR_THR_EMPTY:
		{
			TRACE_(SERIAL, "SR_IIR_THR_EMPTY\n");

			/* Reading IIR cleared this source */
			KeInsertQueueDpc(&DeviceExtension->SendByteDpc, NULL, NULL);
			/* Only the last byte empties the transmitter */
			if (DeviceExtension->OutputBuffer.ReadPosition == DeviceExtension->OutputBuffer.WritePosition)
				Events |= SERIAL_EV_TXEMPTY;

			ret = TRUE;
			break;
		}
		case SR_IIR_DATA_RECEIVED:
		{
			TRACE_(SERIAL, "SR_IIR_DATA_RECEIVED\n");

			/* The source lasts until the DPC reads the receiver: mask it,
			 * the DPC unmasks it */
			WRITE_PORT_UCHAR(SER_IER(ComPortBase),
				READ_PORT_UCHAR(SER_IER(ComPortBase)) & ~SR_IER_DATA_RECEIVED);
			KeInsertQueueDpc(&DeviceExtension->ReceivedByteDpc, NULL, NULL);

			ret = TRUE;
			break;
		}
		case SR_IIR_ERROR:
		{
			UCHAR LSR;
			TRACE_(SERIAL, "SR_IIR_ERROR\n");

			LSR = READ_PORT_UCHAR(SER_LSR(ComPortBase));
			if (LSR & SR_LSR_OVERRUN_ERROR)
			{
				InterlockedIncrement((PLONG)&DeviceExtension->SerialPerfStats.SerialOverrunErrorCount);
				Events |= SERIAL_EV_ERR;
			}
			if (LSR & SR_LSR_PARITY_ERROR)
			{
				InterlockedIncrement((PLONG)&DeviceExtension->SerialPerfStats.ParityErrorCount);
				Events |= SERIAL_EV_ERR;
			}
			if (LSR & SR_LSR_FRAMING_ERROR)
			{
				InterlockedIncrement((PLONG)&DeviceExtension->SerialPerfStats.FrameErrorCount);
				Events |= SERIAL_EV_ERR;
			}
			if (LSR & SR_LSR_BREAK_INT)
			{
				InterlockedIncrement((PLONG)&DeviceExtension->BreakInterruptErrorCount);
				Events |= SERIAL_EV_BREAK;
			}

			ret = TRUE;
			break;
		}
	}
	}

	if (!ret)
		return FALSE;
	Events &= DeviceExtension->WaitMask;
	if (Events)
	{
		InterlockedOr(&DeviceExtension->IsrEvents, Events);
		KeInsertQueueDpc(&DeviceExtension->EventDpc, NULL, NULL);
	}
	return TRUE;
}
