add_library(adapter STATIC
    capture.cpp checksum.cpp fixed_device.cpp guest_clock.cpp guest_memory.cpp memory_table.cpp
    nic_device.cpp peer.cpp process_record.cpp split_ring.cpp vhost_message.cpp vhost_socket.cpp)
target_include_directories(adapter PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(adapter PUBLIC project_flags)

# The order of the last two matters: both are static, and the machine calls the firmware.
add_executable(nic_device nic_device_main.cpp)
target_link_libraries(nic_device PRIVATE adapter machine firmware)

# The part of stage 3 that is complete, by docs/automation.md.
set_target_properties(adapter PROPERTIES NIC_PART 3)

add_executable(fixed_device fixed_device_main.cpp)
target_link_libraries(fixed_device PRIVATE adapter)
