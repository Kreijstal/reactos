/* The fork declares the WaveRT notification interface but lacks its
 * implementation shorthand and PcGetPhysicalDeviceObject export. */
#pragma once
#include <ntifs.h>
#include <ks.h>
#include <portcls.h>

#ifndef IMP_IMiniportWaveRTStreamNotification
typedef IMiniportWaveRTStreamNotification *PMINIPORTWAVERTSTREAMNOTIFICATION;
#define IMP_IMiniportWaveRTStreamNotification                                  \
    STDMETHODIMP AllocateBufferWithNotification(ULONG, ULONG, PMDL *, ULONG *, \
                                                 ULONG *, MEMORY_CACHING_TYPE *); \
    STDMETHODIMP_(VOID) FreeBufferWithNotification(PMDL, ULONG);              \
    STDMETHODIMP RegisterNotificationEvent(PKEVENT);                         \
    STDMETHODIMP UnregisterNotificationEvent(PKEVENT)
#endif

/* Called during PortCls StartDevice. The attached stack keeps its PDO alive
 * through removal. The Pc helper returns a borrowed pointer to that PDO. */
static inline NTSTATUS
BthGetPhysicalDeviceObject(PDEVICE_OBJECT Device, PDEVICE_OBJECT *PhysicalDevice)
{
    PDEVICE_OBJECT Base = IoGetDeviceAttachmentBaseRef(Device);
    if (!Base)
        return STATUS_NO_SUCH_DEVICE;
    *PhysicalDevice = Base;
    ObDereferenceObject(Base);
    return STATUS_SUCCESS;
}
#define PcGetPhysicalDeviceObject BthGetPhysicalDeviceObject
