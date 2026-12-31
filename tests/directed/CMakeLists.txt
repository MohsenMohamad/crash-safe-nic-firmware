# The witnesses of docs/verification/witnesses.md. They need the firmware and the
# device model. Every preset compiles them. The presets that set DIRECTED_TESTS link
# them, when all three libraries exist (docs/automation.md, Results). So add this
# directory behind the directories that define them.
#
# The target property NIC_STAGE says which stage a library has. A library without it has
# stage 1. The lowest of the three decides which rules hold. The rows of stage 2 are
# linked if it is 2 and the preset asks for them with DIRECTED_STAGE. While stage 3 comes
# in parts, NIC_PART says how many of them a library has, 0 without it. The rows of a part
# are linked if all three and the adapter have it and DIRECTED_STAGE is 3.
find_package(GTest REQUIRED)
include(GoogleTest)

add_library(directed_objects OBJECT
    bench.cpp gate_test.cpp order_test.cpp race_test.cpp restart_test.cpp sweep_test.cpp
    timer_test.cpp trace_test.cpp watchdog_test.cpp)
target_link_libraries(directed_objects PUBLIC checks GTest::gtest)

# The rows of stage 2.
add_library(directed_objects_2 OBJECT
    command_test.cpp device_test.cpp driver.cpp mac_table_test.cpp rss_test.cpp
    settings_test.cpp sizes_test.cpp traffic.cpp validator_test.cpp)
target_link_libraries(directed_objects_2 PUBLIC checks GTest::gtest)

# The rows of part 1 of stage 3. All of them need rings.
add_library(directed_objects_3a OBJECT
    chain_error_test.cpp first_queue_test.cpp limiter_test.cpp ring_driver.cpp
    ring_settings_test.cpp ring_test.cpp rings.cpp)
target_link_libraries(directed_objects_3a PUBLIC checks GTest::gtest)

# The rows of part 2: queues that stop, reset and recover.
add_library(directed_objects_3b OBJECT queue_command_test.cpp queue_life_test.cpp queue_load_test.cpp
    queue_reset_test.cpp recovery_test.cpp)
target_link_libraries(directed_objects_3b PUBLIC checks GTest::gtest)

# The rows of part 3: one notification for several chains.
add_library(directed_objects_3c OBJECT coalescing_settings_test.cpp coalescing_test.cpp)
target_link_libraries(directed_objects_3c PUBLIC checks GTest::gtest)

option(DIRECTED_TESTS "Links the witnesses and lists them as tests" OFF)
set(DIRECTED_STAGE 1 CACHE STRING "The last stage whose witnesses are linked")
if(NOT DIRECTED_TESTS)
  return()
endif()

set(missing "")
set(built_stage 2)
foreach(library IN ITEMS firmware model machine)
  if(NOT TARGET ${library})
    list(APPEND missing ${library})
    continue()
  endif()
  get_target_property(stage ${library} NIC_STAGE)
  if(NOT stage)
    set(stage 1)
  endif()
  if(stage LESS built_stage)
    set(built_stage ${stage})
  endif()
endforeach()
include(part.cmake)
# ci/run.sh directed reads these files. If the first one is empty, the tests exist up to
# the stage in the second one and the part in the third one.
file(WRITE "${CMAKE_BINARY_DIR}/directed-missing.txt" "${missing}")
file(WRITE "${CMAKE_BINARY_DIR}/directed-stage.txt" "${built_stage}")
file(WRITE "${CMAKE_BINARY_DIR}/directed-part.txt" "${built_part}")
if(missing)
  return()
endif()

add_executable(directed_tests stage.cpp)
target_compile_definitions(directed_tests
    PRIVATE BUILT_STAGE=${built_stage} BUILT_PART=${built_part}
            BUILT_CARD_PART=${built_card_part})
if(built_stage GREATER_EQUAL 2 AND DIRECTED_STAGE GREATER_EQUAL 2)
  target_link_libraries(directed_tests PRIVATE directed_objects_2)
endif()
if(built_part GREATER_EQUAL 1 AND DIRECTED_STAGE GREATER_EQUAL 3)
  # The clock of a guest is in the adapter.
  target_link_libraries(directed_tests PRIVATE directed_objects_3a adapter)
endif()
if(built_part GREATER_EQUAL 2 AND DIRECTED_STAGE GREATER_EQUAL 3)
  target_link_libraries(directed_tests PRIVATE directed_objects_3b)
endif()
if(built_part GREATER_EQUAL 3 AND DIRECTED_STAGE GREATER_EQUAL 3)
  target_link_libraries(directed_tests PRIVATE directed_objects_3c)
endif()
# The machine calls the firmware, and the firmware calls the machine.
target_link_libraries(directed_tests PRIVATE
    directed_objects GTest::gtest_main "$<LINK_GROUP:RESCAN,machine,model,firmware>")
# The longest one needs almost 300 s with sanitizers on a slow machine of GitHub.
gtest_discover_tests(directed_tests PROPERTIES TIMEOUT 600)
# It takes longer than the share of one CPU of all others, so it starts first.
# CTest reads this file behind the list of the tests.
set(longest_first "${CMAKE_CURRENT_BINARY_DIR}/longest_first.cmake")
file(WRITE "${longest_first}"
    "set_tests_properties(W_LOP_03.QueueAndMboxAllTheTime PROPERTIES COST 1)\n")
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${longest_first}")
