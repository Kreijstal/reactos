
add_library(wow64reg wow64reg.c)
add_dependencies(wow64reg psdk)
target_include_directories(wow64reg INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
