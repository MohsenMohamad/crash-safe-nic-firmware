# The device model. It links without firmware.
add_library(model STATIC device.cpp hardware.cpp)
target_include_directories(model PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(model PUBLIC project_flags)

add_subdirectory(tests)
