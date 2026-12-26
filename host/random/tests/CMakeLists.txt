add_library(random_stand_in STATIC stand_in.cpp stand_in_card.cpp)
target_link_libraries(random_stand_in PUBLIC random_host_parts)

# The program of the random host with the stand-in as its card, and the tests, with both
# rules of LOP-02 (host/checks/rotation.cmake).
add_library(random_rehearsal_main OBJECT rehearsal_main.cpp)
target_link_libraries(random_rehearsal_main PUBLIC random_stand_in)

find_package(GTest REQUIRED)
include(GoogleTest)

add_library(random_host_test_objects OBJECT
    bins_test.cpp campaign_test.cpp command_line_test.cpp commands_test.cpp frames_test.cpp
    fuzz_test.cpp generator_test.cpp player_test.cpp random_test.cpp recording_test.cpp
    replay_test.cpp shrink_test.cpp workers_test.cpp)
target_link_libraries(random_host_test_objects PUBLIC random_stand_in GTest::gtest)
# The repeat of seed 17 starts the program with the same rule, which is at this place with
# the number of the rule behind it.
target_compile_definitions(random_host_test_objects
    PRIVATE RANDOM_REHEARSAL="${CMAKE_CURRENT_BINARY_DIR}/random_rehearsal_")

foreach(every IN ITEMS 4 16)
    add_executable(random_rehearsal_${every} $<TARGET_OBJECTS:random_rehearsal_main>)
    set_target_properties(random_rehearsal_${every} PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(random_rehearsal_${every} PRIVATE random_stand_in rotation_${every})

    add_executable(random_host_tests_${every} $<TARGET_OBJECTS:random_host_test_objects>)
    # Only the link waits for the program: a dependency of the target would build it, with
    # clang-tidy, before any object of these tests (AUT-45).
    set_target_properties(random_host_tests_${every} PROPERTIES
        LINKER_LANGUAGE CXX LINK_DEPENDS $<TARGET_FILE:random_rehearsal_${every}>)
    target_link_libraries(random_host_tests_${every}
        PRIVATE random_stand_in rotation_${every} GTest::gtest_main)
    gtest_discover_tests(random_host_tests_${every} TEST_PREFIX every${every}.)
endforeach()

# The trace of the real card. NOT_RUN of random_host fails it before stage 2.
add_test(NAME TimelineOfARun
    COMMAND ${CMAKE_COMMAND} -D PROGRAM=$<TARGET_FILE:random_host> -D SOURCE=${CMAKE_SOURCE_DIR}
        -D OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/timeline
        -P ${CMAKE_CURRENT_SOURCE_DIR}/timeline_of_a_run.cmake)
