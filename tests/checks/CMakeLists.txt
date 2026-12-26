find_package(GTest REQUIRED)
include(GoogleTest)

# Self-tests of host/checks on records that are written by hand or generated from
# the rules. No firmware and no device model takes part. bench_test.cpp also tests how
# the bench of the witnesses ends, on a machine that replays such a record.
add_library(check_test_objects OBJECT
    ../directed/bench.cpp ../directed/traffic.cpp bench_test.cpp command_test.cpp
    exchange.cpp freedom_test.cpp generator.cpp harness_test.cpp host_test.cpp
    literal_test.cpp load_test.cpp loop_test.cpp register_test.cpp restart_test.cpp
    script.cpp steps.cpp stimulus_test.cpp time_test.cpp trace_test.cpp)
target_link_libraries(check_test_objects PUBLIC checks GTest::gtest)
# With both rules of LOP-02, see host/checks/rotation.cmake.
foreach(every IN ITEMS 4 16)
    add_executable(check_tests_${every} $<TARGET_OBJECTS:check_test_objects>)
    set_target_properties(check_tests_${every} PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(check_tests_${every} PRIVATE checks rotation_${every} GTest::gtest_main)
    gtest_discover_tests(check_tests_${every} TEST_PREFIX every${every}.)
endforeach()
