include_directories(${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl)
add_rpc_files(server ${REACTOS_SOURCE_DIR}/sdk/include/reactos/idl/srvsvc.idl)
spec2def(srvsvc.dll srvsvc.spec ADD_IMPORTLIB)

# The SMB2/3 server engine uses libsmb2's server side (LGPL-2.1)
add_library(srvsvc_smb STATIC
    share.c
    smbauth.c
    smbsrv.c)
target_link_libraries(srvsvc_smb libsmb2)
target_include_directories(srvsvc_smb PRIVATE
    ${REACTOS_SOURCE_DIR}/sdk/lib/3rdparty/libsmb2/include
    ${REACTOS_SOURCE_DIR}/sdk/lib/3rdparty/libsmb2/reactos)
target_compile_definitions(srvsvc_smb PRIVATE UNICODE _UNICODE)
add_dependencies(srvsvc_smb psdk)

add_library(srvsvc MODULE
    rpcserver.c
    srvsvc.c
    srvsvc.rc
    ${CMAKE_CURRENT_BINARY_DIR}/srvsvc_s.c
    ${CMAKE_CURRENT_BINARY_DIR}/srvsvc.def)

set_module_type(srvsvc win32dll UNICODE)
target_link_libraries(srvsvc srvsvc_smb libsmb2 wine)
add_importlibs(srvsvc advapi32 secur32 ws2_32 rpcrt4 msvcrt kernel32 ntdll)
add_cd_file(TARGET srvsvc DESTINATION reactos/system32 FOR all)
