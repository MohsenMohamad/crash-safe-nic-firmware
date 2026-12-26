cmake_minimum_required(VERSION 4.2)
project(crash_safe_nic LANGUAGES C CXX)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# No file is a module, and ccache does not store what is compiled with their flags.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# docs/toolchain.md gives the reason for each flag.
add_library(project_flags INTERFACE)
target_compile_options(project_flags INTERFACE
    -Wall -Wextra -Werror -Wconversion -Wshadow
    "$<$<COMPILE_LANGUAGE:CXX>:-Wsuggest-override;-Wnon-virtual-dtor>"
    "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.")
target_compile_definitions(project_flags INTERFACE _GLIBCXX_ASSERTIONS)
target_link_options(project_flags INTERFACE -Wl,--build-id=sha1)

enable_testing()
add_subdirectory(interface)
add_subdirectory(model)
add_subdirectory(adapter)
add_subdirectory(firmware)
add_subdirectory(firmware/tests)
add_subdirectory(host)
add_subdirectory(tests/reference)
add_subdirectory(tests/checks)
add_subdirectory(tests/cbmc)
add_subdirectory(tests/unit)
# Behind the libraries that it links.
add_subdirectory(tests/directed)
add_subdirectory(tests/rehearsal)
add_subdirectory(tests/rv32)
