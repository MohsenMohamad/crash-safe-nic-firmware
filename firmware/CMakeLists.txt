# The firmware flags of docs/toolchain.md, which gives the reason for each.
add_library(firmware STATIC
    core.c ctrl.c dev.c hal.c health.c mgmt.c pending.c queue.c settings.c trace.c)
target_include_directories(firmware PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_options(firmware PRIVATE
    -ffreestanding
    -Wsign-conversion -Wundef -Wvla -Wmissing-prototypes -Wswitch-enum -Wcast-align
    -Wimplicit-fallthrough)
target_link_libraries(firmware PRIVATE project_flags)
# The stage of docs/plan.md that this firmware implements.
set_target_properties(firmware PROPERTIES NIC_STAGE 2)
# The period of LOP-02 in pass runs. It also puts the limit of LOP-04 in force.
set_target_properties(firmware PROPERTIES NIC_ROTATION 4)
