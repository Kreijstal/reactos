set(hal_dir "${REACTOS_SOURCE_DIR}/hal/halriscv64")
set(ke_dir "${REACTOS_SOURCE_DIR}/ntoskrnl/ke/riscv64")

add_executable(riscv64_boot
    entry.S
    loader.c
    platform.c
    ${hal_dir}/sbi.c
    ${hal_dir}/timer.c
    ${ke_dir}/mp.c
    ${ke_dir}/startup.c)
target_include_directories(riscv64_boot PRIVATE ${hal_dir})
target_compile_options(riscv64_boot PRIVATE
    -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax
    -msmall-data-limit=0 -ffreestanding -fno-stack-protector
    -Wall -Wextra -Werror)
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
endif()
