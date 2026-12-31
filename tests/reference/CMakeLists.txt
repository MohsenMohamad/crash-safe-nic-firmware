find_package(GTest REQUIRED)
include(GoogleTest)

# The reference model against the values of docs/verification/stage-2.md and stage-3.md, written by
# hand, and against the hash vectors that Microsoft publishes.
add_executable(reference_tests
    ../directed/rings.cpp ../directed/traffic.cpp classifier_test.cpp coalescing_test.cpp
    command_test.cpp ring_test.cpp)
target_link_libraries(reference_tests PRIVATE reference GTest::gtest_main)
gtest_discover_tests(reference_tests)
