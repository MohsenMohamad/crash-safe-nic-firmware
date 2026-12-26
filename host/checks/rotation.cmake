# LOP-02 has two rules until the firmware follows the new one (docs/plan.md, Computing
# time). A program with the checks links one of them. That of the real card follows the
# firmware, and the self-tests run with both.
set(period 16)
if(TARGET firmware)
    get_target_property(named firmware NIC_ROTATION)
    if(named STREQUAL "4")
        set(period 4)
    elseif(NOT named STREQUAL "named-NOTFOUND")
        message(FATAL_ERROR "NIC_ROTATION of firmware is ${named}. Only 4 has a meaning.")
    endif()
endif()
foreach(every IN ITEMS 4 16)
    add_library(rotation_${every} OBJECT ${CMAKE_CURRENT_LIST_DIR}/rotation.cpp)
    target_include_directories(rotation_${every} PRIVATE ${CMAKE_SOURCE_DIR})
    target_compile_definitions(rotation_${every} PRIVATE ROTATING_EVERY=${every})
    target_link_libraries(rotation_${every} PRIVATE project_flags)
endforeach()
add_library(firmware_rotation INTERFACE)
target_link_libraries(firmware_rotation INTERFACE $<TARGET_OBJECTS:rotation_${period}>)
# For ci/run.sh rv32 and defects.
file(WRITE "${CMAKE_BINARY_DIR}/firmware-rotation.txt" "${period}")
