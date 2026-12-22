
add_subdirectory(cmd)
add_subdirectory(explorer)
add_subdirectory(filebrowser)
add_subdirectory(progman)
add_subdirectory(rshell)

# The mobile shell and telephony stack use NT 10 exports
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x0A00)
    add_subdirectory(mobileshell)
endif()
