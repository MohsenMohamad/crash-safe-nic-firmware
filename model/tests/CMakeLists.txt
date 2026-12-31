# Tests of the author. They close no row of the witness table.
find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(model_tests classifier_test.cpp coalescing_test.cpp control_queue_test.cpp delivery_test.cpp
                           device_test.cpp events_test.cpp hardware_test.cpp limiter_test.cpp
                           link_notice_test.cpp packets_test.cpp queue_abort_test.cpp
                           queue_command_test.cpp queue_setup_test.cpp queue_stop_test.cpp
                           rings_test.cpp settings_test.cpp slot_test.cpp timer_test.cpp
                           transmit_test.cpp watchdog_test.cpp)
target_link_libraries(model_tests PRIVATE model GTest::gtest_main)
gtest_discover_tests(model_tests TEST_PREFIX model.)

# The stand-in takes the place of the firmware.
add_library(stand_in STATIC stand_in.c)
target_include_directories(stand_in PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(stand_in PRIVATE project_flags)

add_executable(machine_tests access_order_test.cpp guest_clock_test.cpp machine_test.cpp
                             snapshot_test.cpp wait_test.cpp)
target_link_libraries(machine_tests PRIVATE machine stand_in GTest::gtest_main)
gtest_discover_tests(machine_tests TEST_PREFIX model.)

# The process under a front-end that the test plays. Its firmware starts queues.
add_library(small_firmware STATIC small_firmware.c)
target_include_directories(small_firmware PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(small_firmware PRIVATE project_flags)

add_executable(adapter_tests capture_test.cpp nic_device_test.cpp vhost_socket_test.cpp)
target_link_libraries(adapter_tests PRIVATE adapter machine small_firmware GTest::gtest_main)
gtest_discover_tests(adapter_tests TEST_PREFIX model.)
