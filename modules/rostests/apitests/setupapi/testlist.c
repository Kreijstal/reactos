
#define STANDALONE
#include <apitest.h>

extern void func_AcpiBusInformation(void);
extern void func_CM_Get_Device_Interface_List(void);
extern void func_CM_MapCrToWin32Err(void);
extern void func_devclass(void);
extern void func_DeviceInterfaceAlias(void);
extern void func_DevicePowerData(void);
extern void func_DevQuery(void);
extern void func_HidRequests(void);
extern void func_InfCacheRefresh(void);
extern void func_InterfacePresent(void);
extern void func_ProfileItems(void);
extern void func_RestartDisk(void);
extern void func_RestartSystemDevices(void);
extern void func_SetupCopyOEMInf(void);
extern void func_SetupDiCreateDeviceInfo(void);
extern void func_SetupDiDeviceProperty(void);
extern void func_SetupDiGetActualModelsSection(void);
extern void func_SetupDiInstallClassExA(void);
extern void func_SetupDiInstallDevice(void);
extern void func_SetupDiSetClassInstallParams(void);
extern void func_SetupInstallServicesFromInfSectionEx(void);
extern void func_ServiceStartDelete(void);
extern void func_StartedDeviceService(void);
extern void func_StorageControllers(void);
extern void func_StoragePort(void);
extern void func_SwDevice(void);
extern void func_UnregisteredDevice(void);
extern void func_UsbControllerRestart(void);

const struct test winetest_testlist[] =
{
    { "AcpiBusInformation", func_AcpiBusInformation },
    { "CM_Get_Device_Interface_List", func_CM_Get_Device_Interface_List },
    { "CM_MapCrToWin32Err", func_CM_MapCrToWin32Err },
    { "devclass", func_devclass },
    { "DeviceInterfaceAlias", func_DeviceInterfaceAlias },
    { "DevicePowerData", func_DevicePowerData },
    { "DevQuery", func_DevQuery },
    { "HidRequests", func_HidRequests },
    { "InfCacheRefresh", func_InfCacheRefresh },
    { "InterfacePresent", func_InterfacePresent },
    { "ProfileItems", func_ProfileItems },
    { "RestartDisk", func_RestartDisk },
    { "RestartSystemDevices", func_RestartSystemDevices },
    { "SetupCopyOEMInf", func_SetupCopyOEMInf },
    { "SetupDiCreateDeviceInfo", func_SetupDiCreateDeviceInfo },
    { "SetupDiDeviceProperty", func_SetupDiDeviceProperty },
    { "SetupDiGetActualModelsSection", func_SetupDiGetActualModelsSection },
    { "SetupDiInstallClassExA", func_SetupDiInstallClassExA },
    { "SetupDiInstallDevice", func_SetupDiInstallDevice },
    { "SetupDiSetClassInstallParams", func_SetupDiSetClassInstallParams },
    { "SetupInstallServicesFromInfSectionEx", func_SetupInstallServicesFromInfSectionEx },
    { "ServiceStartDelete", func_ServiceStartDelete },
    { "StartedDeviceService", func_StartedDeviceService },
    { "StorageControllers", func_StorageControllers },
    { "StoragePort", func_StoragePort },
    { "SwDevice", func_SwDevice },
    { "UnregisteredDevice", func_UnregisteredDevice },
    { "UsbControllerRestart", func_UsbControllerRestart },
    { 0, 0 }
};
