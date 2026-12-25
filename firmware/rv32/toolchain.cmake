set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR riscv32)
set(CMAKE_C_COMPILER riscv64-unknown-elf-gcc)
set(CMAKE_ASM_COMPILER riscv64-unknown-elf-gcc)
# There is no C library, so CMake cannot link its test program.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
