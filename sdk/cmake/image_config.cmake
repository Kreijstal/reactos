#
# Image composition from a configuration file
#
# What goes onto the BootCD/LiveCD, and therefore into an installed system, is
# declared by an *image configuration file* (boot/bootdata/images/*.ini),
# selected with the REACTOS_IMAGE_CONFIG cache variable:
#
#   cmake ... -DREACTOS_IMAGE_CONFIG=boot/bootdata/images/core.ini
#
# Every file that add_cd_file() places on a medium belongs to a component
# group.  The group comes from the GROUP argument of add_cd_file() when one is
# given, and otherwise from the directory that makes the call, looked up in
# boot/bootdata/images/groups.ini (longest matching source directory wins).
# The image configuration then switches groups and single modules on or off,
# and carries the registry and answer-file settings that belong to the image.
#
# The format is INI because that is what the rest of the setup chain already
# speaks (txtsetup.sif, unattend.inf, the hive INFs), because it reads line by
# line, so CMake can parse it without a helper program, and because comments
# and registry paths full of backslashes need no escaping.  See
# boot/bootdata/images/full.ini for the full syntax.
#

# A STRING, not a FILEPATH: CMake would make a relative FILEPATH given with -D
# absolute against the working directory, and it is meant to be relative to
# the source tree.
set(REACTOS_IMAGE_CONFIG "boot/bootdata/images/full.ini" CACHE STRING
    "Image configuration file that selects the components of the BootCD/LiveCD, relative to the source tree (see boot/bootdata/images)")

set(REACTOS_IMAGE_GROUPS_FILE "${REACTOS_SOURCE_DIR}/boot/bootdata/images/groups.ini")

#
# Read an INI file into the variables
#   <prefix>_SECTIONS          list of the section names, lower case
#   <prefix>_<section>         list of the lines of that section
# Comment lines (';' or '#') and empty lines are dropped.  The lines are
# stored with ';', '[' and ']' encoded (see _image_ini_decode), so they can
# travel through CMake lists unharmed.
#
function(_image_ini_read _file _prefix)
    if(NOT EXISTS "${_file}")
        message(FATAL_ERROR "Image configuration: '${_file}' does not exist")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_file}")

    file(READ "${_file}" _content)
    string(REPLACE "\r" "" _content "${_content}")
    string(REPLACE ";" "@IMG_SC@" _content "${_content}")
    string(REPLACE "[" "@IMG_LB@" _content "${_content}")
    string(REPLACE "]" "@IMG_RB@" _content "${_content}")
    string(REPLACE "\n" ";" _lines "${_content}")

    set(_section "")
    set(_sections "")
    foreach(_line IN LISTS _lines)
        string(STRIP "${_line}" _line)
        if(_line STREQUAL "" OR _line MATCHES "^(@IMG_SC@|#)")
            continue()
        endif()
        if(_line MATCHES "^@IMG_LB@(.+)@IMG_RB@$")
            string(STRIP "${CMAKE_MATCH_1}" _spelling)
            string(TOLOWER "${_spelling}" _section)
            set(_spelling_${_section} "${_spelling}")
            list(APPEND _sections "${_section}")
            set(_sec_${_section} "")
            continue()
        endif()
        if(_section STREQUAL "")
            message(FATAL_ERROR "Image configuration: '${_file}': line outside of a section: ${_line}")
        endif()
        list(APPEND _sec_${_section} "${_line}")
    endforeach()

    list(REMOVE_DUPLICATES _sections)
    set(${_prefix}_SECTIONS "${_sections}" PARENT_SCOPE)
    foreach(_s IN LISTS _sections)
        set(${_prefix}_${_s} "${_sec_${_s}}" PARENT_SCOPE)
        set(${_prefix}_SPELLING_${_s} "${_spelling_${_s}}" PARENT_SCOPE)
    endforeach()
endfunction()

function(_image_ini_decode _var _value)
    string(REPLACE "@IMG_SC@" ";" _value "${_value}")
    string(REPLACE "@IMG_LB@" "[" _value "${_value}")
    string(REPLACE "@IMG_RB@" "]" _value "${_value}")
    set(${_var} "${_value}" PARENT_SCOPE)
endfunction()

# Split "key = value" into lower-case key and value.
function(_image_ini_keyvalue _line _file _keyvar _valuevar)
    if(NOT _line MATCHES "^([^=]+)=(.*)$")
        _image_ini_decode(_line "${_line}")
        message(FATAL_ERROR "Image configuration: '${_file}': expected 'key = value', got: ${_line}")
    endif()
    string(STRIP "${CMAKE_MATCH_1}" _key)
    string(STRIP "${CMAKE_MATCH_2}" _value)
    string(TOLOWER "${_key}" _key)
    set(${_keyvar} "${_key}" PARENT_SCOPE)
    set(${_valuevar} "${_value}" PARENT_SCOPE)
endfunction()

function(_image_ini_bool _var _value _file _what)
    string(TOLOWER "${_value}" _value)
    if(_value MATCHES "^(yes|true|on|1|include)$")
        set(${_var} TRUE PARENT_SCOPE)
    elseif(_value MATCHES "^(no|false|off|0|exclude)$")
        set(${_var} FALSE PARENT_SCOPE)
    else()
        message(FATAL_ERROR "Image configuration: '${_file}': '${_what}' must be yes or no, got '${_value}'")
    endif()
endfunction()

#
# groups.ini: the list of groups and the directory -> group map
#
function(_image_load_groups)
    _image_ini_read("${REACTOS_IMAGE_GROUPS_FILE}" _g)
    foreach(_line IN LISTS _g_groups)
        _image_ini_keyvalue("${_line}" "${REACTOS_IMAGE_GROUPS_FILE}" _name _desc)
        set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_GROUPS "${_name}")
    endforeach()
    get_property(_groups GLOBAL PROPERTY REACTOS_IMAGE_GROUPS)
    foreach(_line IN LISTS _g_directories)
        _image_ini_keyvalue("${_line}" "${REACTOS_IMAGE_GROUPS_FILE}" _dir _group)
        string(TOLOWER "${_group}" _group)
        if(NOT _group IN_LIST _groups)
            message(FATAL_ERROR "Image configuration: '${REACTOS_IMAGE_GROUPS_FILE}': directory '${_dir}' maps to undeclared group '${_group}'")
        endif()
        string(REGEX REPLACE "/+$" "" _dir "${_dir}")
        set_property(GLOBAL PROPERTY "REACTOS_IMAGE_DIRGROUP_${_dir}" "${_group}")
    endforeach()
endfunction()

#
# Load one image configuration file, after the one it includes (if any).
#
function(_image_load_config _file _depth)
    if(_depth GREATER 8)
        message(FATAL_ERROR "Image configuration: include chain too deep at '${_file}'")
    endif()
    get_filename_component(_file "${_file}" ABSOLUTE BASE_DIR "${REACTOS_SOURCE_DIR}")
    get_filename_component(_dir "${_file}" DIRECTORY)
    _image_ini_read("${_file}" _c)
    get_property(_groups GLOBAL PROPERTY REACTOS_IMAGE_GROUPS)

    foreach(_section IN LISTS _c_SECTIONS)
        if(NOT _section MATCHES "^(image|groups|modules|registry|unattend|unattend\\..+)$")
            message(FATAL_ERROR "Image configuration: '${_file}': unknown section [${_section}]")
        endif()
    endforeach()

    # The include applies first, wherever it stands in [image]; this file's
    # own settings, its name included, then override it.
    foreach(_line IN LISTS _c_image)
        _image_ini_keyvalue("${_line}" "${_file}" _key _value)
        if(_key STREQUAL "include")
            math(EXPR _next "${_depth} + 1")
            get_filename_component(_include "${_value}" ABSOLUTE BASE_DIR "${_dir}")
            _image_load_config("${_include}" ${_next})
        endif()
    endforeach()
    foreach(_line IN LISTS _c_image)
        _image_ini_keyvalue("${_line}" "${_file}" _key _value)
        if(_key STREQUAL "include")
            # Done above
        elseif(_key STREQUAL "name")
            set_property(GLOBAL PROPERTY REACTOS_IMAGE_NAME "${_value}")
        elseif(_key STREQUAL "description")
            # Documentation only
        else()
            message(FATAL_ERROR "Image configuration: '${_file}': unknown key '${_key}' in [image]")
        endif()
    endforeach()

    foreach(_line IN LISTS _c_groups)
        _image_ini_keyvalue("${_line}" "${_file}" _group _value)
        if(NOT _group IN_LIST _groups)
            message(FATAL_ERROR "Image configuration: '${_file}': unknown group '${_group}' (groups are declared in ${REACTOS_IMAGE_GROUPS_FILE})")
        endif()
        _image_ini_bool(_on "${_value}" "${_file}" "${_group}")
        set_property(GLOBAL PROPERTY "REACTOS_IMAGE_GROUP_ON_${_group}" ${_on})
    endforeach()

    foreach(_line IN LISTS _c_modules)
        _image_ini_keyvalue("${_line}" "${_file}" _module _value)
        _image_ini_bool(_on "${_value}" "${_file}" "${_module}")
        set_property(GLOBAL PROPERTY "REACTOS_IMAGE_MODULE_ON_${_module}" ${_on})
        set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_MODULE_OVERRIDES "${_module}")
    endforeach()

    # Registry lines are hive INF AddReg lines, kept verbatim.
    foreach(_line IN LISTS _c_registry)
        set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_REGISTRY "${_line}")
    endforeach()

    # [unattend]: key = value pairs for the [Unattend] section of the BootCD
    # answer file.  [unattend.<Section>]: replaces <Section> as a whole.
    foreach(_line IN LISTS _c_unattend)
        _image_ini_keyvalue("${_line}" "${_file}" _key _value)
        get_property(_keys GLOBAL PROPERTY REACTOS_IMAGE_UNATTEND_KEYS)
        if(NOT _key IN_LIST _keys)
            set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_UNATTEND_KEYS "${_key}")
        endif()
        # Keep the spelling of the key for the output
        string(REGEX REPLACE "=.*$" "" _spelling "${_line}")
        string(STRIP "${_spelling}" _spelling)
        set_property(GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_KEY_${_key}" "${_spelling}")
        set_property(GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_VALUE_${_key}" "${_value}")
    endforeach()
    foreach(_section IN LISTS _c_SECTIONS)
        if(_section MATCHES "^unattend\\.(.+)$")
            set(_name "${CMAKE_MATCH_1}")
            # Keep the spelling of the section name for the answer file
            string(REGEX REPLACE "^[^.]*\\." "" _spelling "${_c_SPELLING_${_section}}")
            set_property(GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_SPELLING_${_name}" "${_spelling}")
            get_property(_secs GLOBAL PROPERTY REACTOS_IMAGE_UNATTEND_SECTIONS)
            if(NOT _name IN_LIST _secs)
                set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_UNATTEND_SECTIONS "${_name}")
            endif()
            set_property(GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_SECTION_${_name}" "${_c_${_section}}")
        endif()
    endforeach()
endfunction()

#
# Entry point, called once from the top-level CMakeLists.txt before any
# add_cd_file().
#
function(reactos_load_image_config)
    _image_load_groups()
    get_property(_groups GLOBAL PROPERTY REACTOS_IMAGE_GROUPS)
    foreach(_group IN LISTS _groups)
        set_property(GLOBAL PROPERTY "REACTOS_IMAGE_GROUP_ON_${_group}" TRUE)
    endforeach()
    set_property(GLOBAL PROPERTY REACTOS_IMAGE_NAME "unnamed")

    _image_load_config("${REACTOS_IMAGE_CONFIG}" 0)

    get_property(_name GLOBAL PROPERTY REACTOS_IMAGE_NAME)
    set(_off "")
    foreach(_group IN LISTS _groups)
        get_property(_on GLOBAL PROPERTY "REACTOS_IMAGE_GROUP_ON_${_group}")
        if(NOT _on)
            list(APPEND _off ${_group})
        endif()
    endforeach()
    get_property(_overrides GLOBAL PROPERTY REACTOS_IMAGE_MODULE_OVERRIDES)

    # An image that leaves nothing out takes the files exactly as they are
    # declared; anything else gets the per-image filtered copies made by
    # reactos_image_filter_inf().
    if(_off OR _overrides)
        set_property(GLOBAL PROPERTY REACTOS_IMAGE_FILTERED TRUE)
    else()
        set_property(GLOBAL PROPERTY REACTOS_IMAGE_FILTERED FALSE)
    endif()

    if(_off)
        string(REPLACE ";" ", " _off "${_off}")
        message(STATUS "Image '${_name}' (${REACTOS_IMAGE_CONFIG}): leaving out ${_off}")
    else()
        message(STATUS "Image '${_name}' (${REACTOS_IMAGE_CONFIG}): all component groups")
    endif()

    file(WRITE ${REACTOS_BINARY_DIR}/boot/image-manifest.txt
         "# group\tin-image\tmodule\tfile on the medium\n")

    _image_write_registry_inf()
endfunction()

# Group of the directory currently being processed, from groups.ini.
function(_image_directory_group _var)
    get_property(_group DIRECTORY PROPERTY REACTOS_IMAGE_DIRECTORY_GROUP)
    if(NOT _group)
        file(RELATIVE_PATH _dir "${REACTOS_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}")
        set(_group "base")
        while(TRUE)
            get_property(_mapped GLOBAL PROPERTY "REACTOS_IMAGE_DIRGROUP_${_dir}")
            if(_mapped)
                set(_group "${_mapped}")
                break()
            endif()
            if(NOT _dir MATCHES "/")
                break()
            endif()
            string(REGEX REPLACE "/[^/]*$" "" _dir "${_dir}")
        endwhile()
        set_property(DIRECTORY PROPERTY REACTOS_IMAGE_DIRECTORY_GROUP "${_group}")
    endif()
    set(${_var} "${_group}" PARENT_SCOPE)
endfunction()

# File name that a target's output gets on the medium.
function(_image_target_file_name _target _var)
    if(NOT TARGET "${_target}")
        set(${_var} "" PARENT_SCOPE)
        return()
    endif()
    get_target_property(_type ${_target} TYPE)
    if(_type STREQUAL "UTILITY" OR _type STREQUAL "INTERFACE_LIBRARY")
        set(${_var} "" PARENT_SCOPE)
        return()
    endif()
    get_target_property(_name ${_target} OUTPUT_NAME)
    if(NOT _name)
        set(_name ${_target})
    endif()
    get_target_property(_suffix ${_target} SUFFIX)
    if(_suffix STREQUAL "_suffix-NOTFOUND")
        if(_type STREQUAL "EXECUTABLE")
            set(_suffix ".exe")
        else()
            set(_suffix ".dll")
        endif()
    endif()
    set(${_var} "${_name}${_suffix}" PARENT_SCOPE)
endfunction()

#
# Called by add_cd_file(): decide whether the file(s) of one call go onto the
# media of this image.  <files> are the FILE arguments, <name_on_cd> the
# NAME_ON_CD argument (may be empty or a generator expression).
#
function(reactos_image_wants _var _group _target _name_on_cd _destination)
    set(_files ${ARGN})
    if(NOT _group)
        _image_directory_group(_group)
    else()
        get_property(_groups GLOBAL PROPERTY REACTOS_IMAGE_GROUPS)
        if(NOT _group IN_LIST _groups)
            message(FATAL_ERROR "add_cd_file: unknown GROUP '${_group}' (groups are declared in ${REACTOS_IMAGE_GROUPS_FILE})")
        endif()
    endif()

    # Names under which the image configuration can address this call: the
    # target, and the name of every file on the medium.
    set(_names "")
    if(_name_on_cd AND NOT _name_on_cd MATCHES "^\\$<")
        list(APPEND _names "${_name_on_cd}")
    elseif(_target AND _files MATCHES "^\\$<TARGET_FILE:")
        _image_target_file_name("${_target}" _tname)
        if(_tname)
            list(APPEND _names "${_tname}")
        endif()
    else()
        foreach(_file IN LISTS _files)
            get_filename_component(_fname "${_file}" NAME)
            list(APPEND _names "${_fname}")
        endforeach()
    endif()
    string(TOLOWER "${_names}" _file_names)
    set(_names ${_file_names})
    if(_target)
        string(TOLOWER "${_target}" _target_lc)
        list(INSERT _names 0 "${_target_lc}")
    endif()

    get_property(_on GLOBAL PROPERTY "REACTOS_IMAGE_GROUP_ON_${_group}")
    set(_module "-")
    foreach(_name IN LISTS _names)
        get_property(_set GLOBAL PROPERTY "REACTOS_IMAGE_MODULE_ON_${_name}" SET)
        if(_set)
            get_property(_on GLOBAL PROPERTY "REACTOS_IMAGE_MODULE_ON_${_name}")
            set_property(GLOBAL PROPERTY "REACTOS_IMAGE_MODULE_SEEN_${_name}" TRUE)
            break()
        endif()
    endforeach()

    # Remember the file names that are in and out, for reactos_image_filter_inf()
    set(_names ${_file_names})
    if(_on)
        set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_INCLUDED_FILES ${_names})
        set(_state "yes")
    else()
        set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_EXCLUDED_FILES ${_names})
        set(_state "no")
    endif()

    if(_target)
        set(_module ${_target})
    endif()
    string(REPLACE ";" "," _names "${_names}")
    file(APPEND ${REACTOS_BINARY_DIR}/boot/image-manifest.txt
         "${_group}\t${_state}\t${_module}\t${_destination}/${_names}\n")

    set(${_var} ${_on} PARENT_SCOPE)
endfunction()

#
# Registry delta of the image: [registry] lines become an AddReg INF that is
# appended last to registry.inf, so that it overrides the stock hive INFs both
# for installed systems and for the LiveCD.
#
function(_image_write_registry_inf)
    get_property(_lines GLOBAL PROPERTY REACTOS_IMAGE_REGISTRY)
    set(_inf "${REACTOS_BINARY_DIR}/boot/bootdata/image_registry.inf")
    if(NOT _lines)
        file(REMOVE "${_inf}")
        return()
    endif()
    get_property(_name GLOBAL PROPERTY REACTOS_IMAGE_NAME)
    set(_content "; Generated from ${REACTOS_IMAGE_CONFIG}: registry settings of the '${_name}' image\r\n")
    string(APPEND _content "[Version]\r\nSignature = \"$Windows NT$\"\r\n\r\n[AddReg]\r\n\r\n")
    foreach(_line IN LISTS _lines)
        _image_ini_decode(_line "${_line}")
        string(APPEND _content "${_line}\r\n")
    endforeach()
    file(WRITE "${_inf}.tmp" "${_content}")
    configure_file("${_inf}.tmp" "${_inf}" COPYONLY)
    file(REMOVE "${_inf}.tmp")
endfunction()

# Used by create_registry_hives()
function(reactos_image_registry_inf _var)
    set(_inf "${REACTOS_BINARY_DIR}/boot/bootdata/image_registry.inf")
    get_property(_lines GLOBAL PROPERTY REACTOS_IMAGE_REGISTRY)
    if(_lines)
        set(${_var} "${_inf}" PARENT_SCOPE)
    else()
        set(${_var} "" PARENT_SCOPE)
    endif()
endfunction()

#
# Answer file of the BootCD: <source> with the [unattend] values of the image
# configuration applied.  Returns <source> itself when the image sets none.
#
function(reactos_image_unattend_inf _source _var)
    get_property(_keys GLOBAL PROPERTY REACTOS_IMAGE_UNATTEND_KEYS)
    get_property(_sections GLOBAL PROPERTY REACTOS_IMAGE_UNATTEND_SECTIONS)
    if(NOT _keys AND NOT _sections)
        set(${_var} "${_source}" PARENT_SCOPE)
        return()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source}")

    string(TOLOWER "${_sections}" _sections_lc)
    file(READ "${_source}" _content)
    string(REPLACE "\r" "" _content "${_content}")
    string(REPLACE ";" "@IMG_SC@" _content "${_content}")
    string(REPLACE "[" "@IMG_LB@" _content "${_content}")
    string(REPLACE "]" "@IMG_RB@" _content "${_content}")
    string(REPLACE "\n" ";" _lines "${_content}")

    set(_out "")
    set(_section "")
    set(_skip FALSE)
    set(_pending ${_keys})
    foreach(_line IN LISTS _lines)
        string(STRIP "${_line}" _stripped)
        if(_stripped MATCHES "^@IMG_LB@(.+)@IMG_RB@$")
            set(_new "${CMAKE_MATCH_1}")
            string(TOLOWER "${_new}" _new)
            # Leaving [Unattend]: add the keys it did not have yet
            if(_section STREQUAL "unattend")
                foreach(_key IN LISTS _pending)
                    get_property(_k GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_KEY_${_key}")
                    get_property(_v GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_VALUE_${_key}")
                    list(APPEND _out "${_k} = ${_v}")
                endforeach()
                set(_pending "")
            endif()
            set(_section "${_new}")
            if(_section IN_LIST _sections_lc)
                set(_skip TRUE)
            else()
                set(_skip FALSE)
            endif()
        elseif(_section STREQUAL "unattend" AND _stripped MATCHES "^([^=@]+)=")
            string(STRIP "${CMAKE_MATCH_1}" _key)
            string(TOLOWER "${_key}" _key)
            if(_key IN_LIST _keys)
                get_property(_k GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_KEY_${_key}")
                get_property(_v GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_VALUE_${_key}")
                set(_line "${_k} = ${_v}")
                list(REMOVE_ITEM _pending ${_key})
            endif()
        endif()
        if(NOT _skip)
            list(APPEND _out "${_line}")
        endif()
    endforeach()
    if(_section STREQUAL "unattend")
        foreach(_key IN LISTS _pending)
            get_property(_k GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_KEY_${_key}")
            get_property(_v GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_VALUE_${_key}")
            list(APPEND _out "${_k} = ${_v}")
        endforeach()
    endif()
    foreach(_name IN LISTS _sections)
        get_property(_body GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_SECTION_${_name}")
        get_property(_spelling GLOBAL PROPERTY "REACTOS_IMAGE_UNATTEND_SPELLING_${_name}")
        list(APPEND _out "" "@IMG_LB@${_spelling}@IMG_RB@" ${_body})
    endforeach()

    string(REPLACE ";" "\r\n" _content "${_out}")
    _image_ini_decode(_content "${_content}")
    get_filename_component(_fname "${_source}" NAME)
    set(_dest "${CMAKE_CURRENT_BINARY_DIR}/image/${_fname}")
    file(WRITE "${_dest}.tmp" "${_content}\r\n")
    configure_file("${_dest}.tmp" "${_dest}" COPYONLY)
    file(REMOVE "${_dest}.tmp")
    set(${_var} "${_dest}" PARENT_SCOPE)
endfunction()

#
# An INF that names files from many components (syssetup.inf registers the
# DLLs of half the system) must not name files the image leaves out: setup
# stops with a message box for every DLL it cannot register, and a CopyFiles
# of a missing file prompts for the source media.  This returns the INF to
# put on the media: <source> itself for an image that leaves nothing out, a
# filtered copy otherwise.  The copy is written by reactos_image_finalize(),
# once every add_cd_file() call is known; it lacks every line that names a
# left-out file, and every "Directive = Section" line whose section that
# emptied.
#
function(reactos_image_filter_inf _source _var)
    get_property(_filtered GLOBAL PROPERTY REACTOS_IMAGE_FILTERED)
    if(NOT _filtered)
        set(${_var} "${_source}" PARENT_SCOPE)
        return()
    endif()
    get_filename_component(_fname "${_source}" NAME)
    set(_dest "${CMAKE_CURRENT_BINARY_DIR}/image/${_fname}")
    set_property(GLOBAL APPEND PROPERTY REACTOS_IMAGE_FILTER_INF_JOBS "${_source}|${_dest}")
    set(${_var} "${_dest}" PARENT_SCOPE)
endfunction()

# Regex matching <name> case-insensitively, as one field of an INF line.
function(_image_name_regex _name _var)
    string(REGEX REPLACE "([][+.*()^$?|\\\\])" "\\\\\\1" _escaped "${_name}")
    set(_rx "")
    string(LENGTH "${_escaped}" _len)
    math(EXPR _last "${_len} - 1")
    foreach(_i RANGE ${_last})
        string(SUBSTRING "${_escaped}" ${_i} 1 _c)
        string(TOUPPER "${_c}" _u)
        string(TOLOWER "${_c}" _l)
        if(_u STREQUAL _l)
            string(APPEND _rx "${_c}")
        else()
            string(APPEND _rx "[${_u}${_l}]")
        endif()
    endforeach()
    set(${_var} "(^|[\\\\/, \"=])${_rx}($|[, \"])" PARENT_SCOPE)
endfunction()

function(_image_filter_inf _source _dest _excluded)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source}")
    # Keep the line endings of the source (file(READ) drops the CRs)
    file(READ "${_source}" _head LIMIT 4096 HEX)
    set(_eol "\n")
    if(_head MATCHES "0d0a")
        set(_eol "\r\n")
    endif()
    file(READ "${_source}" _content)
    string(REPLACE "\r" "" _content "${_content}")
    string(REPLACE ";" "@IMG_SC@" _content "${_content}")
    string(REPLACE "[" "@IMG_LB@" _content "${_content}")
    string(REPLACE "]" "@IMG_RB@" _content "${_content}")
    string(REPLACE "\n" ";" _lines "${_content}")

    set(_regexes "")
    foreach(_name IN LISTS _excluded)
        _image_name_regex("${_name}" _rx)
        list(APPEND _regexes "${_rx}")
    endforeach()

    # Pass 1: drop the lines that name a left-out file
    set(_kept "")
    set(_section "")
    set(_emptied "")
    set(_section_lines 0)
    set(_section_dropped 0)
    foreach(_line IN LISTS _lines)
        string(STRIP "${_line}" _stripped)
        if(_stripped MATCHES "^@IMG_LB@([^@]+)@IMG_RB@")
            if(_section AND _section_dropped GREATER 0 AND _section_lines EQUAL _section_dropped)
                list(APPEND _emptied "${_section}")
            endif()
            string(TOLOWER "${CMAKE_MATCH_1}" _section)
            set(_section_lines 0)
            set(_section_dropped 0)
            list(APPEND _kept "${_line}")
            continue()
        endif()
        if(_stripped STREQUAL "" OR _stripped MATCHES "^@IMG_SC@")
            list(APPEND _kept "${_line}")
            continue()
        endif()
        math(EXPR _section_lines "${_section_lines} + 1")
        _image_ini_decode(_decoded "${_stripped}")
        # Comments at the end of the line do not count
        string(REGEX REPLACE "[ \t]*;.*$" "" _decoded "${_decoded}")
        set(_drop FALSE)
        foreach(_rx IN LISTS _regexes)
            if(_decoded MATCHES "${_rx}")
                set(_drop TRUE)
                break()
            endif()
        endforeach()
        if(_drop)
            math(EXPR _section_dropped "${_section_dropped} + 1")
        else()
            list(APPEND _kept "${_line}")
        endif()
    endforeach()
    if(_section AND _section_dropped GREATER 0 AND _section_lines EQUAL _section_dropped)
        list(APPEND _emptied "${_section}")
    endif()

    # Pass 2: drop "Directive = Section" lines that point at an emptied section
    set(_out "")
    foreach(_line IN LISTS _kept)
        string(STRIP "${_line}" _stripped)
        string(REPLACE "\r" "" _stripped "${_stripped}")
        if(_stripped MATCHES "^[A-Za-z]+[ \t]*=[ \t]*([A-Za-z0-9_.]+)$")
            string(TOLOWER "${CMAKE_MATCH_1}" _target)
            if(_target IN_LIST _emptied)
                continue()
            endif()
        endif()
        list(APPEND _out "${_line}")
    endforeach()

    string(REPLACE ";" "${_eol}" _content "${_out}")
    _image_ini_decode(_content "${_content}")
    file(WRITE "${_dest}.tmp" "${_content}")
    configure_file("${_dest}.tmp" "${_dest}" COPYONLY)
    file(REMOVE "${_dest}.tmp")
endfunction()

#
# Called once from the top-level CMakeLists.txt after the last add_cd_file()
# of the source tree (before create_iso_lists()).
#
function(reactos_image_finalize)
    get_property(_overrides GLOBAL PROPERTY REACTOS_IMAGE_MODULE_OVERRIDES)
    foreach(_module IN LISTS _overrides)
        get_property(_seen GLOBAL PROPERTY "REACTOS_IMAGE_MODULE_SEEN_${_module}")
        if(NOT _seen)
            message(WARNING "Image configuration: module '${_module}' is not placed on any medium by this build")
        endif()
    endforeach()

    # A name that is both in and out (same file name in two places) stays.
    get_property(_excluded GLOBAL PROPERTY REACTOS_IMAGE_EXCLUDED_FILES)
    get_property(_included GLOBAL PROPERTY REACTOS_IMAGE_INCLUDED_FILES)
    if(_excluded)
        list(REMOVE_DUPLICATES _excluded)
        if(_included)
            list(REMOVE_ITEM _excluded ${_included})
        endif()
    endif()

    get_property(_jobs GLOBAL PROPERTY REACTOS_IMAGE_FILTER_INF_JOBS)
    foreach(_job IN LISTS _jobs)
        string(REPLACE "|" ";" _job "${_job}")
        list(GET _job 0 _source)
        list(GET _job 1 _dest)
        _image_filter_inf("${_source}" "${_dest}" "${_excluded}")
    endforeach()
endfunction()
