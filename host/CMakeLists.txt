# Readers of the observation record. They know neither firmware nor device model.
add_library(checks STATIC
    checks/check.cpp checks/device_view.cpp checks/host_check.cpp checks/journal.cpp
    checks/limits.cpp checks/loop_check.cpp checks/pass_view.cpp checks/record_check.cpp checks/register_check.cpp
    checks/restart_check.cpp checks/suite.cpp checks/sweep.cpp checks/time_check.cpp
    checks/trace_check.cpp checks/wait_meter.cpp)
target_include_directories(checks PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(checks PUBLIC project_flags)
