/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         Serial port driver
 * FILE:            drivers/dd/serial/create.c
 * PURPOSE:         Serial IRP_MJ_READ/IRP_MJ_WRITE operations
 *
 * PROGRAMMERS:     Hervé Poussineau (hpoussin@reactos.org)
 */

#include "serial.h"

#include <debug.h>

static PVOID
SerialGetUserBuffer(IN PIRP Irp)
{
	ASSERT(Irp);

	if (Irp->MdlAddress)
		return Irp->MdlAddress;
	else
		return Irp->AssociatedIrp.SystemBuffer;
}

/*
 * Reads wait in ReadQueue, in the order they came; only the first one gets
 * data and has its timeouts running. InputBufferLock protects the queue and
 * the state of the first read. IoStatus.Information of a waiting read is the
 * number of bytes it already has.
 */

static DRIVER_CANCEL SerialCancelRead;

static VOID
SerialResetCurrentRead(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension)
{
	/* A timer DPC that is already on its way finds no due time, or a later one */
	DeviceExtension->ReadStarted = FALSE;
	DeviceExtension->ReadTotalDue = 0;
	DeviceExtension->ReadIntervalDue = 0;
	KeCancelTimer(&DeviceExtension->ReadTotalTimer);
	KeCancelTimer(&DeviceExtension->ReadIntervalTimer);
}

/* Ends the first read of the queue. The caller completes the reads in Completed */
static VOID
SerialFinishCurrentRead(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension,
	IN NTSTATUS Status,
	IN OUT PLIST_ENTRY Completed)
{
	PIRP Irp;

	Irp = CONTAINING_RECORD(RemoveHeadList(&DeviceExtension->ReadQueue), IRP, Tail.Overlay.ListEntry);
	SerialResetCurrentRead(DeviceExtension);

	if (IoSetCancelRoutine(Irp, NULL))
	{
		Irp->IoStatus.Status = Status;
		if (!NT_SUCCESS(Status))
			Irp->IoStatus.Information = 0;
		InsertTailList(Completed, &Irp->Tail.Overlay.ListEntry);
	}
	else
	{
		/* The cancel routine waits for the lock and completes it */
		InitializeListHead(&Irp->Tail.Overlay.ListEntry);
	}
}

static VOID
SerialCompleteReads(
	IN PLIST_ENTRY Completed)
{
	PIRP Irp;

	while (!IsListEmpty(Completed))
	{
		Irp = CONTAINING_RECORD(RemoveHeadList(Completed), IRP, Tail.Overlay.ListEntry);
		IoCompleteRequest(Irp, IO_SERIAL_INCREMENT);
	}
}

static VOID
SerialStartReadTimer(
	IN PKTIMER Timer,
	IN PKDPC Dpc,
	IN ULONGLONG Milliseconds,
	OUT PULONGLONG Due)
{
	LARGE_INTEGER Time;

	/* 136 years are enough, and the time below does not overflow */
	Milliseconds = min(Milliseconds, MAXULONG * 1000ULL);

	*Due = KeQueryInterruptTime() + Milliseconds * 10000;
	Time.QuadPart = -(LONGLONG)(Milliseconds * 10000);
	KeSetTimer(Timer, Time, Dpc);
}

static VOID
SerialStartCurrentRead(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension,
	IN ULONG Length)
{
	PSERIAL_TIMEOUTS TimeOuts = &DeviceExtension->SerialTimeOuts;
	ULONGLONG TotalTimeout;

	DeviceExtension->ReadStarted = TRUE;
	DeviceExtension->ReadDontWait = FALSE;
	DeviceExtension->ReadAtLeastOneByte = FALSE;
	DeviceExtension->ReadIntervalTimeout = 0;
	TotalTimeout = TimeOuts->ReadTotalTimeoutConstant +
		(ULONGLONG)TimeOuts->ReadTotalTimeoutMultiplier * Length;

	if (TimeOuts->ReadIntervalTimeout == INFINITE)
	{
		if (TotalTimeout == 0)
		{
			/* read only bytes that are already in buffer */
			DeviceExtension->ReadDontWait = TRUE;
		}
		else if (TimeOuts->ReadTotalTimeoutMultiplier == INFINITE &&
			TimeOuts->ReadTotalTimeoutConstant > 0 &&
			TimeOuts->ReadTotalTimeoutConstant < INFINITE)
		{
			/* read at least one byte, and at most bytes already received;
			 * time out when no byte arrives within ReadTotalTimeoutConstant */
			DeviceExtension->ReadAtLeastOneByte = TRUE;
			TotalTimeout = TimeOuts->ReadTotalTimeoutConstant;
		}
	}
	else
	{
		DeviceExtension->ReadIntervalTimeout = TimeOuts->ReadIntervalTimeout;
	}

	if (TotalTimeout != 0)
	{
		SerialStartReadTimer(&DeviceExtension->ReadTotalTimer, &DeviceExtension->ReadTotalDpc,
			TotalTimeout, &DeviceExtension->ReadTotalDue);
	}
}

/* Gives the received bytes to the waiting reads. InputBufferLock is held */
static VOID
SerialProcessReads(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension,
	IN OUT PLIST_ENTRY Completed)
{
	PIRP Irp;
	ULONG Length;
	PUCHAR Buffer;
	BOOLEAN Received;

	while (!IsListEmpty(&DeviceExtension->ReadQueue))
	{
		Irp = CONTAINING_RECORD(DeviceExtension->ReadQueue.Flink, IRP, Tail.Overlay.ListEntry);
		Length = IoGetCurrentIrpStackLocation(Irp)->Parameters.Read.Length;
		Buffer = SerialGetUserBuffer(Irp);

		if (!DeviceExtension->ReadStarted)
			SerialStartCurrentRead(DeviceExtension, Length);

		Received = FALSE;
		while (Irp->IoStatus.Information < Length &&
			NT_SUCCESS(PopCircularBufferEntry(&DeviceExtension->InputBuffer, &Buffer[Irp->IoStatus.Information])))
		{
			Irp->IoStatus.Information++;
			Received = TRUE;
		}

		if (Irp->IoStatus.Information == Length ||
			DeviceExtension->ReadDontWait ||
			(DeviceExtension->ReadAtLeastOneByte && Irp->IoStatus.Information > 0))
		{
			SerialFinishCurrentRead(DeviceExtension, STATUS_SUCCESS, Completed);
			continue;
		}

		/* The time between two bytes counts from the first byte on */
		if (Received && DeviceExtension->ReadIntervalTimeout != 0)
		{
			SerialStartReadTimer(&DeviceExtension->ReadIntervalTimer, &DeviceExtension->ReadIntervalDpc,
				DeviceExtension->ReadIntervalTimeout, &DeviceExtension->ReadIntervalDue);
		}
		break;
	}
}

VOID
SerialContinueReads(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension)
{
	LIST_ENTRY Completed;
	KIRQL Irql;

	InitializeListHead(&Completed);
	KeAcquireSpinLock(&DeviceExtension->InputBufferLock, &Irql);
	SerialProcessReads(DeviceExtension, &Completed);
	KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);
	SerialCompleteReads(&Completed);
}

VOID
SerialAbortReads(
	IN PSERIAL_DEVICE_EXTENSION DeviceExtension)
{
	LIST_ENTRY Completed;
	KIRQL Irql;

	InitializeListHead(&Completed);
	KeAcquireSpinLock(&DeviceExtension->InputBufferLock, &Irql);
	while (!IsListEmpty(&DeviceExtension->ReadQueue))
		SerialFinishCurrentRead(DeviceExtension, STATUS_CANCELLED, &Completed);
	KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);
	SerialCompleteReads(&Completed);
}

/* The DPC of both read timers */
VOID NTAPI
SerialReadTimeout(
	IN PKDPC Dpc,
	IN PVOID pDeviceExtension, // real type PSERIAL_DEVICE_EXTENSION
	IN PVOID Unused1,
	IN PVOID Unused2)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension = pDeviceExtension;
	PULONGLONG Due;
	LIST_ENTRY Completed;
	KIRQL Irql;

	Due = (Dpc == &DeviceExtension->ReadTotalDpc) ? &DeviceExtension->ReadTotalDue
	                                              : &DeviceExtension->ReadIntervalDue;

	InitializeListHead(&Completed);
	KeAcquireSpinLock(&DeviceExtension->InputBufferLock, &Irql);
	if (DeviceExtension->ReadStarted && *Due != 0 && KeQueryInterruptTime() >= *Due)
	{
		SerialFinishCurrentRead(DeviceExtension, STATUS_TIMEOUT, &Completed);
		SerialProcessReads(DeviceExtension, &Completed);
	}
	KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);
	SerialCompleteReads(&Completed);
}

static VOID NTAPI
SerialCancelRead(
	IN PDEVICE_OBJECT DeviceObject,
	IN PIRP Irp)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
	LIST_ENTRY Completed;
	KIRQL Irql;

	IoReleaseCancelSpinLock(Irp->CancelIrql);

	InitializeListHead(&Completed);
	KeAcquireSpinLock(&DeviceExtension->InputBufferLock, &Irql);
	if (DeviceExtension->ReadQueue.Flink == &Irp->Tail.Overlay.ListEntry)
		SerialResetCurrentRead(DeviceExtension);
	RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
	SerialProcessReads(DeviceExtension, &Completed);
	KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);

	Irp->IoStatus.Status = STATUS_CANCELLED;
	Irp->IoStatus.Information = 0;
	IoCompleteRequest(Irp, IO_NO_INCREMENT);
	SerialCompleteReads(&Completed);
}

NTSTATUS NTAPI
SerialRead(
	IN PDEVICE_OBJECT DeviceObject,
	IN PIRP Irp)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension;
	LIST_ENTRY Completed;
	KIRQL Irql;
	NTSTATUS Status;

	TRACE_(SERIAL, "IRP_MJ_READ\n");

	DeviceExtension = (PSERIAL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
	Irp->IoStatus.Information = 0;

	if (IoGetCurrentIrpStackLocation(Irp)->Parameters.Read.Length == 0)
	{
		Status = STATUS_SUCCESS;
		goto ByeBye;
	}
	if (SerialGetUserBuffer(Irp) == NULL)
	{
		Status = STATUS_INVALID_PARAMETER;
		goto ByeBye;
	}

	InitializeListHead(&Completed);
	KeAcquireSpinLock(&DeviceExtension->InputBufferLock, &Irql);

	/* The port takes its waiting reads down after it left this state */
	if (DeviceExtension->PnpState != dsStarted)
	{
		KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);
		Status = STATUS_NO_SUCH_DEVICE;
		goto ByeBye;
	}

	(VOID)IoSetCancelRoutine(Irp, SerialCancelRead);
	if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL))
	{
		KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);
		Status = STATUS_CANCELLED;
		goto ByeBye;
	}

	IoMarkIrpPending(Irp);
	InsertTailList(&DeviceExtension->ReadQueue, &Irp->Tail.Overlay.ListEntry);
	SerialProcessReads(DeviceExtension, &Completed);
	KeReleaseSpinLock(&DeviceExtension->InputBufferLock, Irql);
	SerialCompleteReads(&Completed);
	return STATUS_PENDING;

ByeBye:
	Irp->IoStatus.Status = Status;
	IoCompleteRequest(Irp, IO_NO_INCREMENT);
	return Status;
}

NTSTATUS NTAPI
SerialWrite(
	IN PDEVICE_OBJECT DeviceObject,
	IN PIRP Irp)
{
	PIO_STACK_LOCATION Stack;
	PSERIAL_DEVICE_EXTENSION DeviceExtension;
	ULONG Length;
	ULONG_PTR Information = 0;
	PUCHAR Buffer;
	KIRQL Irql;
	NTSTATUS Status = STATUS_SUCCESS;

	TRACE_(SERIAL, "IRP_MJ_WRITE\n");

	/* FIXME: pend operation if possible */
	/* FIXME: use write timeouts */

	Stack = IoGetCurrentIrpStackLocation(Irp);
	Length = Stack->Parameters.Write.Length;
	Buffer = SerialGetUserBuffer(Irp);
	DeviceExtension = (PSERIAL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;

	/* A port has no position, the offset has no meaning */
	if (Buffer == NULL && Length != 0)
	{
		Status = STATUS_INVALID_PARAMETER;
		goto ByeBye;
	}

	Status = IoAcquireRemoveLock(&DeviceExtension->RemoveLock, ULongToPtr(DeviceExtension->ComPort));
	if (!NT_SUCCESS(Status))
		goto ByeBye;

	/* push  bytes into output buffer */
	KeAcquireSpinLock(&DeviceExtension->OutputBufferLock, &Irql);
	while (Information < Length)
	{
		Status = PushCircularBufferEntry(&DeviceExtension->OutputBuffer, Buffer[Information]);
		if (!NT_SUCCESS(Status))
		{
			if (Status == STATUS_BUFFER_TOO_SMALL)
			{
				KeReleaseSpinLock(&DeviceExtension->OutputBufferLock, Irql);
				SerialSendByte(NULL, DeviceExtension, NULL, NULL);
				KeAcquireSpinLock(&DeviceExtension->OutputBufferLock, &Irql);
				continue;
			}
			else
			{
				WARN_(SERIAL, "Buffer overrun on COM%lu\n", DeviceExtension->ComPort);
				DeviceExtension->SerialPerfStats.BufferOverrunErrorCount++;
				break;
			}
		}
		Information++;
	}
	KeReleaseSpinLock(&DeviceExtension->OutputBufferLock, Irql);
	IoReleaseRemoveLock(&DeviceExtension->RemoveLock, ULongToPtr(DeviceExtension->ComPort));

	/* send bytes */
	SerialSendByte(NULL, DeviceExtension, NULL, NULL);

ByeBye:
	Irp->IoStatus.Information = Information;
	Irp->IoStatus.Status = Status;
	IoCompleteRequest(Irp, IO_NO_INCREMENT);
	return Status;
}

/* Writes end when their bytes are in the output buffer; this waits until they are sent */
NTSTATUS NTAPI
SerialFlush(
	IN PDEVICE_OBJECT DeviceObject,
	IN PIRP Irp)
{
	PSERIAL_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
	PUCHAR ComPortBase = ULongToPtr(DeviceExtension->BaseAddress);
	LARGE_INTEGER Delay;
	NTSTATUS Status;
	BOOLEAN Empty;
	KIRQL Irql;

	TRACE_(SERIAL, "IRP_MJ_FLUSH_BUFFERS\n");

	Status = IoAcquireRemoveLock(&DeviceExtension->RemoveLock, Irp);
	if (NT_SUCCESS(Status))
	{
		Delay.QuadPart = -10000; /* 1 ms */
		while (DeviceExtension->PnpState == dsStarted)
		{
			KeAcquireSpinLock(&DeviceExtension->OutputBufferLock, &Irql);
			Empty = IsCircularBufferEmpty(&DeviceExtension->OutputBuffer);
			KeReleaseSpinLock(&DeviceExtension->OutputBufferLock, Irql);
			if (Empty && (READ_PORT_UCHAR(SER_LSR(ComPortBase)) & SR_LSR_TSR_EMPTY))
				break;

			/* A slow port needs minutes for a full buffer; let the thread end */
			if (KeDelayExecutionThread(UserMode, TRUE, &Delay) != STATUS_SUCCESS)
			{
				Status = STATUS_CANCELLED;
				break;
			}
		}
		IoReleaseRemoveLock(&DeviceExtension->RemoveLock, Irp);
	}

	Irp->IoStatus.Information = 0;
	Irp->IoStatus.Status = Status;
	IoCompleteRequest(Irp, IO_NO_INCREMENT);
	return Status;
}
