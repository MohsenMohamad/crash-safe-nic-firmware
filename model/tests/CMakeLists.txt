# Tests of the author. They close no row of the witness table.
find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(model_tests device_test.cpp events_test.cpp hardware_test.cpp timer_test.cpp)
target_link_libraries(model_tests PRIVATE model GTest::gtest_main)
gtest_discover_tests(model_tests TEST_PREFIX model.)
