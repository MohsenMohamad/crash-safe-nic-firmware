# The RV32 build of the firmware. A project of its own, because the rest of the
# repository needs the native compilers. The job `rv32` builds and measures it.
cmake_minimum_required(VERSION 4.2)
set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/toolchain.cmake")
project(crash_safe_nic_rv32 LANGUAGES C ASM)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# The flags of the rows *All* and *RV32* in docs/toolchain.md, which gives the
# reason for each. The firmware library adds its own.
cmake_path(GET CMAKE_CURRENT_LIST_DIR PARENT_PATH firmware)
cmake_path(GET firmware PARENT_PATH repository)
add_library(project_flags INTERFACE)
target_compile_options(project_flags INTERFACE
    -Wall -Wextra -Werror -Wconversion -Wshadow
    -march=rv32imc_zicsr -mabi=ilp32 -mstrict-align
    -Os -ffunction-sections
    -fstack-usage -Wstack-usage=256 -fcallgraph-info=su
    "-ffile-prefix-map=${repository}=.")
target_link_options(project_flags INTERFACE
    -march=rv32imc_zicsr -mabi=ilp32 -nostdlib
    -Wl,--gc-sections -Wl,--fatal-warnings -Wl,--build-id=sha1)
# The bare-metal compiler has no C library and no <string.h>.
include_directories(include)

# The same sources as in the native build.
add_subdirectory(.. firmware)

# What runs a firmware on the bare CPU.
add_library(rv32 OBJECT access.c memory.c run.c start.S)
target_include_directories(rv32 PRIVATE ../..)
target_compile_options(rv32 PRIVATE -ffreestanding)
target_link_libraries(rv32 PRIVATE project_flags)
# Without this, GCC turns the loop of memset into a call of memset.
set_source_files_properties(memory.c PROPERTIES
    COMPILE_OPTIONS -fno-tree-loop-distribute-patterns)

# What an image is made of, and `gcc` behind it, is added after the call.
function(add_image name)
    add_executable(${name} ${ARGN})
    target_link_options(${name} PRIVATE "-T${CMAKE_CURRENT_SOURCE_DIR}/image.ld")
    target_link_libraries(${name} PRIVATE rv32 project_flags)
    set_target_properties(${name} PROPERTIES
        SUFFIX .elf LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/image.ld")
endfunction()

add_image(firmware_image)
target_link_libraries(firmware_image PRIVATE firmware gcc)

# Each sample breaks one limit. The job builds them one by one and expects that.
foreach(sample IN ITEMS cycle data depth frame indirect ram size unknown)
    add_image(sample_${sample} EXCLUDE_FROM_ALL samples/${sample}.c)
    target_include_directories(sample_${sample} PRIVATE ../..)
    target_compile_options(sample_${sample} PRIVATE -ffreestanding)
    target_link_libraries(sample_${sample} PRIVATE gcc)
endforeach()
