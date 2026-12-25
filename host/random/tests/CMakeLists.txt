find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(random_host_tests
    commands_test.cpp frames_test.cpp random_test.cpp)
target_link_libraries(random_host_tests PRIVATE random_host_parts GTest::gtest_main)
gtest_discover_tests(random_host_tests)
