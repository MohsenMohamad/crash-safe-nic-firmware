add_library(adapter STATIC
    checksum.cpp fixed_device.cpp guest_memory.cpp memory_table.cpp peer.cpp split_ring.cpp
    vhost_message.cpp)
target_include_directories(adapter PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(adapter PUBLIC project_flags)

add_executable(fixed_device fixed_device_main.cpp)
target_link_libraries(fixed_device PRIVATE adapter)
