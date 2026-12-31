# The device model. It links without firmware. Its rings are those of the adapter.
add_library(model STATIC chains.cpp classifier.cpp coalescing.cpp device.cpp discard.cpp hardware.cpp
                         limiter.cpp queues.cpp settings.cpp)
target_include_directories(model PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(model PUBLIC project_flags adapter)

# The device model with the native build of the firmware. The firmware functions
# stay undefined here. An executable links `machine` and then `firmware`.
add_library(machine STATIC machine.cpp native_cpu.c)
target_link_libraries(machine PUBLIC model)

# The stage whose parts are complete, by docs/automation.md.
set_target_properties(model machine PROPERTIES NIC_STAGE 2 NIC_PART 2)

add_subdirectory(tests)
