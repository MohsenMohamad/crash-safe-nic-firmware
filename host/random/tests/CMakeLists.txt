add_library(random_stand_in STATIC
    stand_in.cpp stand_in_card.cpp stand_in_memory.cpp stand_in_queues.cpp stand_in_reconciler.cpp)
target_link_libraries(random_stand_in PUBLIC random_host_parts)

# The program of the random host with the stand-in as its card.
add_executable(random_rehearsal rehearsal_main.cpp)
target_link_libraries(random_rehearsal PRIVATE random_stand_in)

find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(random_host_tests
    bins_test.cpp campaign_test.cpp command_line_test.cpp commands_test.cpp driver_test.cpp
    frames_test.cpp fuzz_test.cpp generator_test.cpp player_test.cpp queues_test.cpp
    random_test.cpp recording_test.cpp replay_test.cpp shrink_test.cpp workers_test.cpp)
target_link_libraries(random_host_tests PRIVATE random_stand_in GTest::gtest_main)
# The repeat of seed 17 starts this program. Only the link waits for it: a dependency of the
# target would build it, with clang-tidy, before any object of these tests (AUT-45).
target_compile_definitions(random_host_tests
    PRIVATE RANDOM_REHEARSAL="$<TARGET_FILE:random_rehearsal>")
set_property(TARGET random_host_tests PROPERTY LINK_DEPENDS $<TARGET_FILE:random_rehearsal>)
gtest_discover_tests(random_host_tests)

# The trace of the real card. NOT_RUN of random_host fails it before stage 2.
add_test(NAME TimelineOfARun
    COMMAND ${CMAKE_COMMAND} -D PROGRAM=$<TARGET_FILE:random_host> -D SOURCE=${CMAKE_SOURCE_DIR}
        -D OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/timeline
        -P ${CMAKE_CURRENT_SOURCE_DIR}/timeline_of_a_run.cmake)
