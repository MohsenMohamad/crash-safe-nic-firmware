# The firmware flags of docs/toolchain.md, which gives the reason for each.
add_library(firmware STATIC
    core.c ctrl.c dev.c hal.c health.c mgmt.c pending.c queue.c settings.c trace.c)
target_include_directories(firmware PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(firmware PRIVATE
    -ffreestanding
    -Wsign-conversion -Wundef -Wvla -Wmissing-prototypes -Wswitch-enum -Wcast-align
    -Wimplicit-fallthrough)
target_link_libraries(firmware PRIVATE project_flags)
# The stage of docs/plan.md that this firmware implements, and the part of the next one.
set_target_properties(firmware PROPERTIES NIC_STAGE 2 NIC_PART 3)
