# CBMC reads these files as they are (tools/nict/bounded.py). Here the compilers and
# clang-tidy read them too. Nothing links them.
foreach(name IN ITEMS edit length validate)
    add_library(bounded_${name} OBJECT ${name}.c)
    target_include_directories(bounded_${name} PRIVATE ${CMAKE_SOURCE_DIR})
    target_link_libraries(bounded_${name} PRIVATE project_flags)
endforeach()
# One command of settings_edit. CBMC gets each of them.
target_compile_definitions(bounded_edit PRIVATE COMMAND=0x0000)

add_library(bounded_samples OBJECT samples/units.c)
target_include_directories(bounded_samples PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(bounded_samples PRIVATE project_flags)
