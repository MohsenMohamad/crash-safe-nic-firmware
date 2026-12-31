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
    campaign.cpp command_line.cpp commands.cpp driver.cpp frames.cpp fuzz.cpp generator.cpp
    generator_queues.cpp identity.cpp player.cpp random.cpp recording.cpp replay.cpp shrink.cpp
    wire_tap.cpp workers.cpp)
add_dependencies(random_host_parts random_host_commit)
target_include_directories(random_host_parts PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(random_host_parts PUBLIC checks project_flags)

# The real card. It is complete for the lowest stage of its parts, and the programs answer
# NOT_RUN before stage 2. The queues come with part 2 of stage 3 and coalescing with part 3,
# in all three as well. The explorer uses this card too.
add_library(real_card INTERFACE)
target_link_libraries(real_card INTERFACE machine firmware)
foreach(part IN ITEMS firmware model machine)
    string(TOUPPER ${part} name)
    set(stage $<TARGET_PROPERTY:${part},NIC_STAGE>)
    set(last_part $<TARGET_PROPERTY:${part},NIC_PART>)
    target_compile_definitions(real_card INTERFACE
        ${name}_STAGE=$<IF:$<BOOL:${stage}>,${stage},1>
        ${name}_PART=$<IF:$<BOOL:${last_part}>,${last_part},0>)
endforeach()
add_library(random_host_card INTERFACE)
target_link_libraries(random_host_card INTERFACE random_host_parts real_card)

add_executable(random_host main.cpp)
target_link_libraries(random_host PRIVATE random_host_card)

# With the option, build this target alone: every object asks for the coverage that only
# libFuzzer brings. Without it, the program runs inputs from files.
option(RANDOM_FUZZER "Link fuzz_commands with libFuzzer, which needs Clang" OFF)
add_executable(fuzz_commands fuzz_target.cpp)
target_link_libraries(fuzz_commands PRIVATE random_host_card)
if(RANDOM_FUZZER)
    target_compile_options(project_flags INTERFACE -fsanitize=fuzzer-no-link)
    target_link_options(fuzz_commands PRIVATE -fsanitize=fuzzer)
else()
    target_sources(fuzz_commands PRIVATE fuzz_files.cpp)
endif()

add_subdirectory(tests)
