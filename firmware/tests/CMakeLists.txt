# Tests of the firmware's author. They close no row of the verification tables.
find_package(GTest REQUIRED)
include(GoogleTest)

# The memory functions of the RV32 build, under names that do not replace those of
# the C library.
add_library(rv32_memory OBJECT ../rv32/memory.c)
target_include_directories(rv32_memory PRIVATE ../rv32/include)
target_compile_definitions(rv32_memory PRIVATE
    memcpy=rv32_memcpy memmove=rv32_memmove memset=rv32_memset memcmp=rv32_memcmp)
target_link_libraries(rv32_memory PRIVATE project_flags)

add_executable(firmware_tests
    command_test.cpp commands.cpp loop_test.cpp memory_test.cpp queue_fixture.cpp
    queue_reset_test.cpp queue_stop_test.cpp queue_test.cpp recovery_test.cpp
    reset_test.cpp restart_test.cpp scripted_device.cpp seam.c select_test.cpp
    start_test.cpp sweep_test.cpp validate_test.cpp varying_words_test.cpp)
target_link_libraries(firmware_tests PRIVATE firmware rv32_memory project_flags GTest::gtest_main)
gtest_discover_tests(firmware_tests TEST_PREFIX "firmware/")
