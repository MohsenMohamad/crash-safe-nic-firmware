cmake_minimum_required(VERSION 4.2)
project(crash_safe_nic LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# docs/toolchain.md gives the reason for each flag.
add_library(project_flags INTERFACE)
target_compile_options(project_flags INTERFACE
    -Wall -Wextra -Werror -Wconversion -Wshadow -Wsuggest-override -Wnon-virtual-dtor
    "-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.")
target_compile_definitions(project_flags INTERFACE _GLIBCXX_ASSERTIONS)
target_link_options(project_flags INTERFACE -Wl,--build-id=sha1)

enable_testing()
add_subdirectory(adapter)
add_subdirectory(tests/unit)
