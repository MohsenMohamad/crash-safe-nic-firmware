find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(unit_tests checksum_test.cpp)
target_link_libraries(unit_tests PRIVATE adapter GTest::gtest_main)
gtest_discover_tests(unit_tests)
