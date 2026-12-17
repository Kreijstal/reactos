
option(ENABLE_NOUVEAU "Include the experimental GF114/GP106 GOP miniport on installation media" OFF)

include(rosmesa.cmake)

add_subdirectory(displays)
add_subdirectory(font)
add_subdirectory(miniport)
add_subdirectory(videoprt)
add_subdirectory(watchdog)
add_subdirectory(wddm)

