# Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(it8613sensor MODULE it8613sensor.c it8613sensor.rc)
set_module_type(it8613sensor kernelmodedriver)
add_importlibs(it8613sensor ntoskrnl hal)

add_executable(it8613test test.c)
set_module_type(it8613test win32cui)
add_importlibs(it8613test setupapi msvcrt kernel32)
