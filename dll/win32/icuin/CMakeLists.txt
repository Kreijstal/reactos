
spec2def(icuin.dll icuin.spec ADD_IMPORTLIB)

add_library(icuin MODULE ${CMAKE_CURRENT_BINARY_DIR}/icuin.def)
set_target_properties(icuin PROPERTIES LINKER_LANGUAGE C)
set_module_type(icuin win32dll ENTRYPOINT 0)
add_cd_file(TARGET icuin DESTINATION reactos/system32 FOR all)
