/* The kernel publishes a native DOS-device link. CreateFileW takes its
 * Win32 spelling, not the object-manager path from the shared header. */
#pragma once
#include <wine/winebth_native.h>
#undef WINEBTH_AUTH_DEVICE_PATH
#define WINEBTH_AUTH_DEVICE_PATH L"\\\\.\\WINEBTHAUTH"
