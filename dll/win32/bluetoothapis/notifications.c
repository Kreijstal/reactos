/* Validate the variable-sized device handle event before handing it to
 * the classic Bluetooth authentication callback. */
#include <stdarg.h>
#include <stddef.h>
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <cfgmgr32.h>
#include <winioctl.h>
#include <bthsdpdef.h>
#include <bluetoothapis.h>
#include <bthledef.h>
#include <bthdef.h>
#include <bthioctl.h>
#include <wine/winebth.h>

DWORD CALLBACK
BtAuthNotification(HCMNOTIFICATION notify, PVOID context, CM_NOTIFY_ACTION action,
                   PCM_NOTIFY_EVENT_DATA event, DWORD size)
{
    PCM_NOTIFY_CALLBACK callback = (PCM_NOTIFY_CALLBACK)context;
    const SIZE_T offset = offsetof(CM_NOTIFY_EVENT_DATA, u.DeviceHandle.Data);

    if (action != CM_NOTIFY_ACTION_DEVICECUSTOMEVENT)
        return ERROR_SUCCESS;
    if (!callback || !event || size < offset ||
        event->FilterType != CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE ||
        event->u.DeviceHandle.DataSize > size - offset ||
        event->u.DeviceHandle.DataSize < sizeof(struct winebth_authentication_request))
        return ERROR_INVALID_DATA;

    return callback(notify, NULL, action, event, size);
}
