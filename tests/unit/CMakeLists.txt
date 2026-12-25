find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(unit_tests
    checksum_test.cpp fixed_device_test.cpp guest_driver.c guest_memory_test.cpp peer_test.cpp
    split_ring_test.cpp vhost_message_test.cpp)
target_link_libraries(unit_tests PRIVATE adapter GTest::gtest_main)
gtest_discover_tests(unit_tests)
