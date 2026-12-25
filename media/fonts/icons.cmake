# Uno Fluent Icons (Apache License 2.0), a free replacement for the icon fonts
# "Segoe MDL2 Assets" and "Segoe Fluent Icons" of Windows. The font is not kept
# in the tree: it is downloaded once at configure time, pinned by SHA-256.
# Without it (offline build, download refused) programs show boxes instead of
# their symbols.

set(UNO_ICONS_COMMIT c9e1e9e9186d38f6fe1eb46284136e612a420604)
set(UNO_ICONS_URL "https://raw.githubusercontent.com/unoplatform/uno.fonts/${UNO_ICONS_COMMIT}/webfonts/Uno%20Fluent%20Icons/uno-fluentui-assets.ttf"
    CACHE STRING "Where to download the icon font from")
set(_icons_hash 2573f53b71ebee599dfc94c60e1ea848d6d20e7e777d2c65d063822850e738b6)
set(_icons_file ${CMAKE_CURRENT_BINARY_DIR}/uno-fluentui-assets.ttf)

if(EXISTS ${_icons_file})
    file(SHA256 ${_icons_file} _have)
    if(NOT _have STREQUAL _icons_hash)
        file(REMOVE ${_icons_file})
    endif()
endif()
if(NOT EXISTS ${_icons_file})
    # EXPECTED_HASH would make a failed download a configure error.
    file(DOWNLOAD "${UNO_ICONS_URL}" ${_icons_file}.part TIMEOUT 60 STATUS _status)
    list(GET _status 0 _code)
    if(_code EQUAL 0)
        file(SHA256 ${_icons_file}.part _have)
        if(NOT _have STREQUAL _icons_hash)
            set(_code 1)
            set(_status "SHA-256 ${_have}, expected ${_icons_hash}")
        endif()
    endif()
    if(_code EQUAL 0)
        file(RENAME ${_icons_file}.part ${_icons_file})
    else()
        file(REMOVE ${_icons_file}.part)
        message(WARNING "fonts: could not download the icon font (${_status}); symbols in modern programs will be missing")
    endif()
endif()
if(EXISTS ${_icons_file})
    add_cd_file(FILE ${_icons_file} DESTINATION reactos/Fonts FOR all)
    # The license has to come with every copy of the font
    add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/doc/UnoFluentIcons/LICENSE.md DESTINATION reactos/system32 NAME_ON_CD uno-fluent-icons-license.txt FOR all)
endif()
