# The device model. It links without firmware.
add_library(model STATIC device.cpp hardware.cpp settings.cpp)
target_include_directories(model PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(model PUBLIC project_flags)

# The device model with the native build of the firmware. The firmware functions
# stay undefined here. An executable links `machine` and then `firmware`.
add_library(machine STATIC machine.cpp native_cpu.c)
target_link_libraries(machine PUBLIC model)

add_subdirectory(tests)
