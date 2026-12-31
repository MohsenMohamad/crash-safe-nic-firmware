# What the host may expect. It knows the specification only: no register, no firmware
# and no device model.
add_library(reference STATIC
    reference/classifier.cpp reference/coalescing.cpp reference/command.cpp
    reference/ring.cpp reference/settings.cpp)
target_include_directories(reference PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(reference PUBLIC project_flags)

# Readers of the observation record. They know neither firmware nor device model.
add_library(checks STATIC
    checks/bank.cpp checks/check.cpp checks/class_check.cpp checks/command_check.cpp
    checks/command_view.cpp checks/coverage.cpp checks/device_view.cpp
    checks/drain_check.cpp checks/host_check.cpp checks/host_view.cpp
    checks/invariants.cpp checks/journal.cpp checks/judged.cpp checks/limits.cpp checks/loop_check.cpp checks/pass_view.cpp
    checks/queue_check.cpp
    checks/queue_coverage.cpp checks/reachability.cpp checks/reconciler_view.cpp checks/record_check.cpp checks/register_check.cpp
    checks/restart_check.cpp checks/ring_check.cpp checks/ring_view.cpp
    checks/settings_view.cpp checks/suite.cpp checks/sweep.cpp checks/time_check.cpp
    checks/trace_check.cpp checks/wait_meter.cpp checks/wire_check.cpp)
target_include_directories(checks PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(checks PUBLIC reference project_flags)

add_subdirectory(random)
add_subdirectory(explore)
