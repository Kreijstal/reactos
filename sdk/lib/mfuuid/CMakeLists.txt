include_directories(BEFORE ${REACTOS_SOURCE_DIR}/sdk/include/psdk/mf)
add_library(mfuuid
    mfplay.c
    mfuuid.c)

add_dependencies(mfuuid psdk wineheaders)
