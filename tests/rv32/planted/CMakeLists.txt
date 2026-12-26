# The RV32 image with one planted fault in its device accesses. The job `rv32` runs each
# of them on a recording and expects the difference. A project of its own, so that the
# image itself is built without anything from here.
cmake_minimum_required(VERSION 4.2)
cmake_path(SET repository NORMALIZE "${CMAKE_CURRENT_LIST_DIR}/../../..")
set(CMAKE_TOOLCHAIN_FILE "${repository}/firmware/rv32/toolchain.cmake")
project(crash_safe_nic_planted LANGUAGES C ASM)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_subdirectory("${repository}/firmware/rv32" image EXCLUDE_FROM_ALL)

# The linker leads every write of the firmware to the planted function, which can still
# reach the real one.
foreach(fault IN ITEMS address extra hang missing order trap value wait width)
    add_executable(${fault} ${fault}.c)
    target_include_directories(${fault} PRIVATE ${repository})
    target_compile_options(${fault} PRIVATE -ffreestanding)
    target_link_options(${fault} PRIVATE
        "-T${repository}/firmware/rv32/image.ld" -Wl,--wrap=device_write32)
    target_link_libraries(${fault} PRIVATE rv32 project_flags firmware gcc)
    set_target_properties(${fault} PROPERTIES SUFFIX .elf)
endforeach()
