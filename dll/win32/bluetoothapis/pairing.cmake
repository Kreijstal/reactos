# Apply the lifetime changes only to our build copy. A callback can need
# bluetooth_auth_lock while CM_Unregister_Notification waits for it to exit.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${api}/main.c")
file(READ "${api}/main.c" main)

function(bt_replace old new)
    string(FIND "${main}" "${old}" pos)
    if(pos EQUAL -1)
        message(FATAL_ERROR "Unsupported BluetoothApis source. See drivers/bluetooth/libernt/README.md")
    endif()
    string(REPLACE "${old}" "${new}" main "${main}")
    set(main "${main}" PARENT_SCOPE)
endfunction()

bt_replace("static DWORD bluetooth_auth_register( void )" [=[
/* Called with bluetooth_auth_lock held. Detach first, then drain callbacks. */
static DWORD bluetooth_auth_release_idle( void )
{
    HCMNOTIFICATION notify = bluetooth_auth_event_notify;
    DWORD ret;
    if (!notify || !list_empty( &bluetooth_auth_listeners ) ||
        !list_empty( &bluetooth_auth_wizard_listeners ))
        return ERROR_SUCCESS;

    bluetooth_auth_event_notify = NULL;
    ReleaseSRWLockExclusive( &bluetooth_auth_lock );
    ret = CM_Unregister_Notification( notify );
    AcquireSRWLockExclusive( &bluetooth_auth_lock );
    return ret;
}

static DWORD bluetooth_auth_register( void )]=])

bt_replace([=[    if (!DeviceIoControl( winebth_auth, IOCTL_WINEBTH_AUTH_REGISTER, NULL, 0, NULL, 0, &bytes, NULL ))
        ret = GetLastError();]=] [=[    if (!DeviceIoControl( winebth_auth, IOCTL_WINEBTH_AUTH_REGISTER, NULL, 0, NULL, 0, &bytes, NULL ))
    {
        ret = GetLastError();
        bluetooth_auth_release_idle();
    }]=])
bt_replace([=[    if (list_empty( &bluetooth_auth_listeners ))
    {
        ret = bluetooth_auth_register();]=] [=[    if (!bluetooth_auth_event_notify)
    {
        ret = bluetooth_auth_register();]=])
bt_replace([=[    if (list_empty( &bluetooth_auth_listeners ))
    {
        ret = CM_Unregister_Notification( bluetooth_auth_event_notify );
        if (ret)
            ERR( "CM_Unregister_Notification failed: %#lx\n", ret );
    }]=] [=[    free( listener );
    ret = bluetooth_auth_release_idle();]=])

# The pending operation owns the wizard reference. Its callback may fire
# multiple times or not at all. Retire the reference on every completion.
bt_replace([=[done:
    if (!--listener->refcount)
    {
        list_remove( &listener->entry );
        free( listener );
    }]=] [=[done:
    return;]=])
bt_replace([=[        listener->addr = device_info->Address;
        list_add_tail( &bluetooth_auth_wizard_listeners, &listener->entry );]=] [=[        listener->refcount = 1;
        listener->addr = device_info->Address;
        list_add_tail( &bluetooth_auth_wizard_listeners, &listener->entry );]=])
bt_replace([=[            ReleaseSRWLockExclusive( &bluetooth_auth_lock );
            return ERROR_OUTOFMEMORY;]=] [=[            bluetooth_auth_release_idle();
            ReleaseSRWLockExclusive( &bluetooth_auth_lock );
            return ERROR_OUTOFMEMORY;]=])
bt_replace([=[    if (auth_radio == INVALID_HANDLE_VALUE)
        return GetLastError();]=] [=[    if (auth_radio == INVALID_HANDLE_VALUE)
    {
        ret = GetLastError();
        goto auth_complete;
    }]=])
bt_replace([=[    return ret;
}

DWORD WINAPI BluetoothRemoveDevice]=] [=[auth_complete:
    AcquireSRWLockExclusive( &bluetooth_auth_lock );
    if (!--listener->refcount)
    {
        list_remove( &listener->entry );
        free( listener );
    }
    bluetooth_auth_release_idle();
    ReleaseSRWLockExclusive( &bluetooth_auth_lock );
    return ret;
}

DWORD WINAPI BluetoothRemoveDevice]=])

file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/main.c" CONTENT "${main}" @ONLY)
