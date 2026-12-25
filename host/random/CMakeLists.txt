# The random host. It drives any card behind interface/testbench.hpp and lets
# host/checks judge it, so the library needs neither firmware nor device model.

# The commit is part of each replay file. ALL is left out, because the library asks for it.
add_custom_target(random_host_commit
    COMMAND ${CMAKE_COMMAND} -D SOURCE=${CMAKE_SOURCE_DIR}
        -D HEADER=${CMAKE_BINARY_DIR}/generated/host/random/commit.hpp
        -P ${CMAKE_CURRENT_SOURCE_DIR}/commit.cmake
    BYPRODUCTS ${CMAKE_BINARY_DIR}/generated/host/random/commit.hpp
    VERBATIM)

add_library(random_host_parts STATIC
    campaign.cpp command_line.cpp commands.cpp frames.cpp generator.cpp identity.cpp
    player.cpp random.cpp replay.cpp shrink.cpp workers.cpp)
add_dependencies(random_host_parts random_host_commit)
target_include_directories(random_host_parts PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(random_host_parts PUBLIC checks project_flags)

# The real card. It is complete for the lowest stage of its parts, and the programs answer
# NOT_RUN before stage 2.
add_library(random_host_card INTERFACE)
target_link_libraries(random_host_card INTERFACE random_host_parts machine firmware)
foreach(part IN ITEMS firmware model machine)
    string(TOUPPER ${part} name)
    set(stage $<TARGET_PROPERTY:${part},NIC_STAGE>)
    target_compile_definitions(random_host_card INTERFACE
        ${name}_STAGE=$<IF:$<BOOL:${stage}>,${stage},1>)
endforeach()

add_executable(random_host main.cpp)
target_link_libraries(random_host PRIVATE random_host_card)

add_subdirectory(tests)
