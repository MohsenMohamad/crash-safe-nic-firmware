add_library(adapter STATIC checksum.cpp)
target_include_directories(adapter PUBLIC ${CMAKE_SOURCE_DIR})
target_link_libraries(adapter PUBLIC project_flags)
