
list(APPEND SOURCE
    AcpiBusInformation.c
    CM_Get_Device_Interface_List.c
    CM_MapCrToWin32Err.c
    DeviceInterfaceAlias.c
    SetupCopyOEMInf.c
    devclass.c
    DevicePowerData.c
    DevQuery.c
    HidRequests.c
    InfCacheRefresh.c
    InterfacePresent.c
    ProfileItems.c
    RestartDisk.c
    RestartSystemDevices.c
    SetupDiCreateDeviceInfo.c
    SetupDiDeviceProperty.c
    SetupDiInstallClassExA.c
    SetupDiInstallDevice.c
    SetupDiGetActualModelsSection.c
    SetupDiSetClassInstallParams.c
    SetupInstallServicesFromInfSectionEx.c
    ServiceStartDelete.c
    StartedDeviceService.c
    StorageControllers.c
    StoragePort.c
    SwDevice.c
    UnregisteredDevice.c
    UsbControllerRestart.c
    testlist.c)

add_executable(setupapi_apitest ${SOURCE})
set_module_type(setupapi_apitest win32cui)
target_link_libraries(setupapi_apitest uuid)
add_importlibs(setupapi_apitest advapi32 hid setupapi user32 ole32 shell32 shlwapi msvcrt kernel32 ntdll)
add_rostests_file(TARGET setupapi_apitest)
