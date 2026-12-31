# The runs of the native build that the job `rv32` repeats on the RV32 image.
include(${CMAKE_SOURCE_DIR}/tests/directed/part.cmake)
add_library(rv32_recordings OBJECT
    recordings.cpp ../directed/rings.cpp ../directed/traffic.cpp)
target_link_libraries(rv32_recordings PUBLIC random_host_card)

add_executable(rv32_recorder recorder_main.cpp)
target_compile_definitions(rv32_recorder 
    PRIVATE BUILT_PART=${built_part} BUILT_CARD_PART=${built_card_part})
target_link_libraries(rv32_recorder PRIVATE rv32_recordings)

# The recordings on the card of tests/rehearsal, which has rings. So they are ready before
# the real one has them.
find_package(GTest REQUIRED)
include(GoogleTest)
add_executable(rv32_recording_tests recordings_test.cpp)
target_link_libraries(rv32_recording_tests
    PRIVATE rv32_recordings rehearsal GTest::gtest_main)
gtest_discover_tests(rv32_recording_tests TEST_PREFIX rv32.)
