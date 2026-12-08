
# Two DLLs that want the same base address
foreach(_name reloc_a reloc_b)
    add_library(${_name} MODULE reloc.c)
    set_module_type(${_name} win32dll ENTRYPOINT DllMain 12 IMAGEBASE 0x60000000)
    add_importlibs(${_name} kernel32 ntdll)
    add_dependencies(${_name} psdk)
    add_rostests_file(TARGET ${_name})
endforeach()
