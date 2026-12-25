# Declarations only. The library compiles them, so that both compilers and
# clang-tidy see them before anyone implements them.
add_library(interface_declarations OBJECT declarations.c declarations.cpp)
target_include_directories(interface_declarations PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(interface_declarations PRIVATE project_flags)
