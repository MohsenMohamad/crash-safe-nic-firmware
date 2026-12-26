find_package(GTest REQUIRED)
include(GoogleTest)

# A card and a firmware made of the rules of docs/spec, and the checks of stage 2 on
# them: right in every free way, and with each planted defect.
add_library(rehearsal STATIC card.cpp machine.cpp program.cpp)
target_link_libraries(rehearsal PUBLIC checks)

add_library(rehearsal_test_objects OBJECT
    ../directed/traffic.cpp coverage_test.cpp freedom_test.cpp play.cpp)
target_link_libraries(rehearsal_test_objects PUBLIC rehearsal GTest::gtest)

# The rows of tests/directed on the rehearsal. The prefix keeps them apart from the rows
# on the real card, which `ci/run.sh directed` selects.
add_library(rehearse_objects OBJECT rows_main.cpp units.cpp)
target_link_libraries(rehearse_objects PUBLIC directed_objects directed_objects_2 rehearsal)

# With both rules of LOP-02, see host/checks/rotation.cmake.
foreach(every IN ITEMS 4 16)
    add_executable(rehearsal_tests_${every} $<TARGET_OBJECTS:rehearsal_test_objects>)
    set_target_properties(rehearsal_tests_${every} PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(rehearsal_tests_${every}
        PRIVATE rehearsal rotation_${every} GTest::gtest_main)
    gtest_discover_tests(rehearsal_tests_${every} TEST_PREFIX every${every}.)

    add_executable(rehearse_${every} $<TARGET_OBJECTS:rehearse_objects>)
    set_target_properties(rehearse_${every} PROPERTIES LINKER_LANGUAGE CXX)
    target_link_libraries(rehearse_${every}
        PRIVATE directed_objects directed_objects_2 rehearsal rotation_${every})
    # The long rows of stage 1 take over a minute with the sanitizers and run on the real
    # card anyway. `rehearse_<n>` without arguments runs them too.
    gtest_discover_tests(rehearse_${every} TEST_PREFIX rehearsal.every${every}.
        TEST_FILTER "-W_LOP_03.QueueAndMbox*:W_LOP_07.*:GATE_01.*")
endforeach()

# The defects of docs/verification/stage-2.md: the row that must find each one, and the
# check and the rule of the first violation. The trigger must be there with the defect
# too. F-112 needs a build with sanitizers and
# R-01 another reference model, so both wait for the qualification.
# With the same defect the neighbor, if one is named, passes.
function(finds defect row violation)
  foreach(every IN ITEMS 4 16)
    set(name defect.every${every}.${defect})
    add_test(NAME ${name}
        COMMAND rehearse_${every} --defect=${defect} --gtest_filter=${row}*)
    set_tests_properties(${name} PROPERTIES
        PASS_REGULAR_EXPRESSION "FIRST CHECK ${violation} "
        FAIL_REGULAR_EXPRESSION "TRIGGER missing")
    if(ARGN)
      add_test(NAME ${name}.neighbor
          COMMAND rehearse_${every} --defect=${defect} --gtest_filter=${ARGN}*)
      set_tests_properties(${name}.neighbor PROPERTIES
          FAIL_REGULAR_EXPRESSION "0 tests from 0")
    endif()
  endforeach()
endfunction()
finds(F-01 W_CTL_03.Second "CHK-ACK . CTL-18" W_CTL_01.Worked)
finds(F-02 W_CTL_05.NeighborOneTooMany "CHK-BANK . CTL-11" W_CTL_05.BothListsFull)
finds(F-03 W_CTL_17.WrongKey "CHK-BANK . CTL-01" W_CTL_14.Whole)
finds(F-04 W_CTL_16.Transmit "CHK-ACK . CTL-20" W_CTL_14.Whole)
finds(F-05 W_CTL_15.NeighborLargest "CHK-ACK . CTL-20" W_CTL_14.Whole)
finds(F-06 W_CTL_18.Pairs "CHK-BANK . CTL-16" W_CTL_13.)
finds(F-07 W_SET_21.Frame "CHK-ACK . CCX-06" W_CTL_14.Whole)
finds(F-08 W_CTL_08.NeighborTruncated "CHK-BANK . CTL-13" W_CTL_08.Whole)
finds(F-42 W_CTL_01.Worked "CHK-WINDOW . CCX-01" W_CTL_11.First)
finds(F-49 W_CTL_22.Without "CHK-ACK . HIF-02" W_CTL_25.Every)
finds(F-50 W_CTL_06.Multicast "CHK-BANK . CTL-12" W_CTL_06.NeighborFull)
finds(F-51 W_CTL_11.First "CHK-ACK . CTL-15" W_CTL_39.Deletes)
finds(F-52 W_CTL_12.Host "CHK-HOST . CTL-14" W_CTL_12.NeighborMulticast)
finds(F-53 W_CTL_25.Every "CHK-BANK . COA-04" W_CTL_25.NeighborAllPairs)
finds(F-59 W_CTL_08.Whole "CHK-LOOP . LOP-04" W_CTL_01.Worked)
finds(F-79 W_CTL_06.Multicast "CHK-REG . address map" W_CTL_06.NeighborFull)
finds(F-81 W_SET_22.Waits "CHK-REG . TBL-03" W_SET_22.Neighbor)
finds(F-82 W_SET_18.Largest "CHK-REG . TBL-04" W_SET_18.Neighbor)
finds(F-95 W_CTL_31.Neighbor "CHK-ACK . HIF-02" W_CTL_31.Truncated)
finds(F-96 W_CTL_31.Truncated "CHK-BANK . CTL-13" W_CTL_08.NeighborTruncated)
finds(F-113 W_SET_21.LostEventsBetween "CHK-TIME . LOP-05" W_SET_21.FrameHolds)
finds(F-114 W_CTL_38.Sixteen "CHK-ACK . CTL-15" W_CTL_38.NeighborFirst)
finds(F-115 W_CTL_34.Long "CHK-ACK . CTL-01" W_CTL_34.Neighbor)
finds(F-116 W_CTL_33.High "CHK-ACK . CTL-20" W_CTL_14.Whole)
finds(F-117 W_SET_24.WaitsAfter "CHK-WINDOW . CCX-01" W_SET_21.FrameHolds)
finds(F-118 W_SET_23.Generation "CHK-ACK . CCX-06" W_SET_23.Neighbor)
finds(F-119 */W_CPU_20_Refused. "CHK-RESTART . start step 1" */W_CPU_20_Accepted.)
finds(F-120 W_CTL_35.Every "CHK-BANK . CTL-01" W_CTL_10.Neighbor)
finds(M-08 W_SET_11.Empty "CHK-CLASS . RXC-01" W_SET_14.NeighborAll)
finds(M-09 W_SET_21.Frame "CHK-CLASS . RXC-01" W_SET_21.NeighborFrame)
finds(M-27 W_CTL_19.Published "CHK-CLASS . RXC-01" W_CTL_15.Every)
finds(M-28 W_CTL_20.NeighborAll "CHK-CLASS . RXC-01" W_CTL_21.NeighborWithout)
finds(M-40 W_SET_02.Same "CHK-REG . BEH-01" W_SET_02.Neighbor)
finds(M-43 W_CTL_28.Tagged "CHK-CLASS . RXC-01" W_CTL_28.NeighborComplete)
finds(M-44 W_CTL_28.First "CHK-CLASS . RXC-01" W_CTL_28.NeighborComplete)
finds(M-52 W_CTL_27.Fixed "CHK-CLASS . RXC-01" W_SET_11.Neighbor)
finds(M-56 W_SET_19.TooShort "CHK-CLASS . RXC-01" W_SET_19.Neighbor)
finds(M-70 W_CTL_41.Byte4 "CHK-CLASS . RXC-01" W_CTL_41.Byte3)
finds(M-71 W_CTL_36.Udpv6 "CHK-CLASS . RXC-01" W_CTL_21.Ports)
finds(M-72 W_SET_26.Link "CHK-CLASS . RXC-01" W_SET_26.NeighborLink)
finds(M-73 W_SET_28.Second "CHK-REG . DEV-04" W_SET_28.Misuse)
finds(M-74 */W_CTL_37.NoPorts/IPv4_version_5 "CHK-CLASS . RXC-01" */W_CTL_37_Legal.NeighborPorts/F3)
# CHK-LOOP sees the wrong comparison before the time is over.
set_tests_properties(defect.every4.F-113 defect.every16.F-113 PROPERTIES ENVIRONMENT "NICT_CHECK_OFF=CHK-LOOP")
