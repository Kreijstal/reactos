set(hal_dir "${REACTOS_SOURCE_DIR}/hal/halriscv64")
set(ke_dir "${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64")

add_executable(riscv64_boot
    entry.S
    loader.c
    pe.c
    platform.c
    ${hal_dir}/sbi.c
    ${hal_dir}/timer.c
    ${ke_dir}/mp.c
    ${ke_dir}/startup.c)
target_include_directories(riscv64_boot PRIVATE ${hal_dir})
set(rv_options
    -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax
    -msmall-data-limit=0 -ffreestanding -fno-stack-protector
    -Wall -Wextra -Werror)
target_compile_options(riscv64_boot PRIVATE ${rv_options})
target_link_options(riscv64_boot PRIVATE "-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/virt.ld")
set_target_properties(riscv64_boot PROPERTIES
    SUFFIX ".elf"
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/virt.ld")

find_program(RISCV64_QEMU qemu-system-riscv64)
set(RISCV64_BIOS "default" CACHE STRING "OpenSBI firmware file or QEMU default")
if(RISCV64_QEMU)
    function(add_virt_test memory harts)
        add_test(NAME rv64-virt-${memory}
            COMMAND "${RISCV64_QEMU}" -machine virt -m ${memory}M -smp ${harts}
                -nodefaults -nographic -serial stdio -bios "${RISCV64_BIOS}"
                -kernel $<TARGET_FILE:riscv64_boot>)
        set_tests_properties(rv64-virt-${memory} PROPERTIES
            TIMEOUT 15
            FAIL_REGULAR_EXPRESSION "RV64 FAIL"
            PASS_REGULAR_EXPRESSION "RV64 PASS ram=${memory}MiB Sv39 timer harts=${harts}")
    endfunction()
    add_virt_test(128 1)
    add_virt_test(512 4)

    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(rv64_pe_entry tests/entry.c)
    target_include_directories(rv64_pe_entry PRIVATE ${hal_dir})
    target_compile_options(rv64_pe_entry PRIVATE ${rv_options})
    target_link_options(rv64_pe_entry PRIVATE "-Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/tests/entry.ld")
    set_target_properties(rv64_pe_entry PROPERTIES SUFFIX ".elf"
        LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/entry.ld")

    set(images native.exe machine.exe entry.exe range.exe overlap.exe rwx.exe
        fixup.exe block.exe imports.exe truncated.exe missing.exe self.exe badpointer.exe)
    add_custom_command(OUTPUT ${images}
        COMMAND "${CMAKE_OBJCOPY}" -O binary --only-section=.text --only-section=.data
                $<TARGET_FILE:rv64_pe_entry> entry.bin
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/make_pe.py" entry.bin
        BYPRODUCTS entry.bin
        DEPENDS rv64_pe_entry tests/make_pe.py VERBATIM)
    add_custom_target(rv64_test_images DEPENDS ${images})
    add_dependencies(riscv64_boot rv64_test_images)

    function(add_pe_test name expected)
        add_test(NAME rv64-pe-${name}
            COMMAND "${RISCV64_QEMU}" -machine virt -m 128M -smp 2
                -nodefaults -nographic -serial stdio -bios "${RISCV64_BIOS}"
                -kernel $<TARGET_FILE:riscv64_boot>
                -initrd "${CMAKE_CURRENT_BINARY_DIR}/${name}.exe")
        set_tests_properties(rv64-pe-${name} PROPERTIES TIMEOUT 15
            PASS_REGULAR_EXPRESSION "${expected}")
        if(name STREQUAL "native")
            set_tests_properties(rv64-pe-${name} PROPERTIES FAIL_REGULAR_EXPRESSION "RV64 FAIL")
        else()
            set_tests_properties(rv64-pe-${name} PROPERTIES FAIL_REGULAR_EXPRESSION "RV64 PASS|PE entry returned")
        endif()
    endfunction()
    add_pe_test(native "RV64 PE entry returned success")
    add_pe_test(machine "RV64 FAIL machine")
    add_pe_test(entry "RV64 FAIL entry")
    add_pe_test(range "RV64 FAIL section range")
    add_pe_test(overlap "RV64 FAIL section overlap")
    add_pe_test(rwx "RV64 FAIL section permissions")
    add_pe_test(fixup "RV64 FAIL relocation block")
    add_pe_test(block "RV64 FAIL relocation block")
    add_pe_test(imports "RV64 FAIL unsupported directory")
    add_pe_test(truncated "RV64 FAIL section table")
    add_pe_test(missing "RV64 FAIL missing relocations")
    add_pe_test(self "RV64 FAIL relocation block")
    add_pe_test(badpointer "RV64 FAIL PE entry reported failure")
endif()
