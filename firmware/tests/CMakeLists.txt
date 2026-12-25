# Tests of the firmware's author. They close no row of the verification tables.
find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(firmware_tests
    loop_test.cpp restart_test.cpp scripted_device.cpp seam.c select_test.cpp start_test.cpp
    sweep_test.cpp)
target_link_libraries(firmware_tests PRIVATE firmware project_flags GTest::gtest_main)
gtest_discover_tests(firmware_tests TEST_PREFIX "firmware/")
