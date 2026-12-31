# The explorer with the stand-in card of the random host.
add_library(explorer_stand_in STATIC stand_in.cpp)
target_link_libraries(explorer_stand_in PUBLIC explorer random_stand_in)

find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(explorer_tests
    guest_test.cpp path_test.cpp relevant_test.cpp world_test.cpp)
target_link_libraries(explorer_tests PRIVATE explorer_stand_in GTest::gtest_main)
gtest_discover_tests(explorer_tests)
