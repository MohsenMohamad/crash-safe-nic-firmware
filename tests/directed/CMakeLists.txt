# The witnesses of docs/verification/witnesses.md. They need the firmware and the
# device model. Every preset compiles them. The presets that set DIRECTED_TESTS link
# them, when all three libraries exist (docs/automation.md, Results). So add this
# directory behind the directories that define them.
find_package(GTest REQUIRED)
include(GoogleTest)

add_library(directed_objects OBJECT
    bench.cpp gate_test.cpp order_test.cpp race_test.cpp restart_test.cpp sweep_test.cpp
    timer_test.cpp trace_test.cpp watchdog_test.cpp)
target_link_libraries(directed_objects PUBLIC checks GTest::gtest_main)

option(DIRECTED_TESTS "Links the witnesses and lists them as tests" OFF)
if(NOT DIRECTED_TESTS)
  return()
endif()

set(missing "")
foreach(library IN ITEMS firmware model machine)
  if(NOT TARGET ${library})
    list(APPEND missing ${library})
  endif()
endforeach()
# ci/run.sh directed reads this file. An empty one means that the tests exist.
file(WRITE "${CMAKE_BINARY_DIR}/directed-missing.txt" "${missing}")
if(missing)
  return()
endif()

# The firmware and the device model of stage 1.
add_executable(directed_tests stage.cpp)
target_compile_definitions(directed_tests PRIVATE BUILT_STAGE=1)
# The machine calls the firmware, and the firmware calls the machine.
target_link_libraries(directed_tests PRIVATE
    directed_objects "$<LINK_GROUP:RESCAN,machine,model,firmware>")
gtest_discover_tests(directed_tests PROPERTIES TIMEOUT 300)
