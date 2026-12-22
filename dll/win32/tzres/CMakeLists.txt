
add_library(tzres MODULE tzres.rc)
set_module_type(tzres win32dll ENTRYPOINT 0 UNICODE)
add_dependencies(tzres psdk)
add_cd_file(TARGET tzres DESTINATION reactos/system32 FOR all)
