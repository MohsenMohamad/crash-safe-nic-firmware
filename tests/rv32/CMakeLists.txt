# The runs of the native build that the job `rv32` repeats on the RV32 image.
add_executable(rv32_recorder recorder_main.cpp recordings.cpp)
target_link_libraries(rv32_recorder PRIVATE random_host_card)
