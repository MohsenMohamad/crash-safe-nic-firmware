find_package(GTest REQUIRED)
include(GoogleTest)

# A card and a firmware made of the rules of docs/spec, and the checks of stage 2 on
# them: right in every free way, and with each planted defect.
add_library(rehearsal STATIC card.cpp engine.cpp machine.cpp program.cpp)
target_link_libraries(rehearsal PUBLIC checks)

add_executable(rehearsal_tests
    ../directed/rings.cpp ../directed/traffic.cpp coalescing_sample_test.cpp
    coverage_test.cpp freedom_test.cpp
    life_freedom_test.cpp life_sample_test.cpp play.cpp
    ring_freedom_test.cpp ring_play.cpp ring_sample_test.cpp)
target_link_libraries(rehearsal_tests PRIVATE rehearsal GTest::gtest_main)
gtest_discover_tests(rehearsal_tests)

# The rows of tests/directed on the rehearsal. The prefix keeps them apart from the rows
# on the real card, which `ci/run.sh directed` selects.
add_library(rehearse_objects OBJECT rows_main.cpp units.cpp)
target_link_libraries(rehearse_objects PUBLIC directed_objects directed_objects_2 rehearsal)

add_executable(rehearse ../directed/stage.cpp $<TARGET_OBJECTS:rehearse_objects>)
target_compile_definitions(rehearse PRIVATE BUILT_STAGE=2 BUILT_PART=0 BUILT_CARD_PART=0)
target_link_libraries(rehearse PRIVATE directed_objects directed_objects_2 rehearsal)
# The long rows of stage 1 take over a minute with the sanitizers and run on the real card
# anyway. `rehearse` without arguments runs them too.
gtest_discover_tests(rehearse TEST_PREFIX rehearsal.
    TEST_FILTER "-W_LOP_03.QueueAndMbox*:W_LOP_07.*:GATE_01.*")

# All rows again on the card with rings, and those of part 1 of stage 3.
add_executable(rehearse_rings ../directed/stage.cpp $<TARGET_OBJECTS:rehearse_objects>)
target_compile_definitions(rehearse_rings PRIVATE BUILT_STAGE=2 BUILT_PART=1 BUILT_CARD_PART=1)
target_link_libraries(rehearse_rings PRIVATE
    directed_objects directed_objects_2 directed_objects_3a rehearsal)
gtest_discover_tests(rehearse_rings TEST_PREFIX rehearsal.rings.
    TEST_FILTER "-W_LOP_03.QueueAndMbox*:W_LOP_07.*:GATE_01.*")

# The rows on the card whose queues stop. Most of those without rings run above only.
add_executable(rehearse_life ../directed/stage.cpp $<TARGET_OBJECTS:rehearse_objects>)
target_compile_definitions(rehearse_life PRIVATE BUILT_STAGE=2 BUILT_PART=2 BUILT_CARD_PART=2)
target_link_libraries(rehearse_life PRIVATE
    directed_objects directed_objects_2 directed_objects_3a directed_objects_3b rehearsal)
set(without_rings W_CTL_* Header/* Event/* Input/* Sizes/* Profile/* W_LOP_0* GATE_01.*)
string(JOIN ":" without_rings ${without_rings})
gtest_discover_tests(rehearse_life TEST_PREFIX rehearsal.life. TEST_FILTER "-${without_rings}")

# The rows of part 3, and those above again on the card that collects notifications. The
# three that take longest leave coalescing off, so they run above only.
add_executable(rehearse_coalescing ../directed/stage.cpp $<TARGET_OBJECTS:rehearse_objects>)
target_compile_definitions(rehearse_coalescing PRIVATE BUILT_STAGE=2 BUILT_PART=3 BUILT_CARD_PART=3)
target_link_libraries(rehearse_coalescing PRIVATE
    directed_objects directed_objects_2 directed_objects_3a directed_objects_3b
    directed_objects_3c rehearsal)
gtest_discover_tests(rehearse_coalescing TEST_PREFIX rehearsal.coalescing.
    TEST_FILTER "-${without_rings}:W_CPU_12.NoRequest*:W_RST_11.Everything*:W_LOP_12.Hundred*")

# The defects of docs/verification/stage-2.md: the row that must find each one, and the
# check and the rule of the first violation. The trigger must be there with the defect
# too. F-112 needs a build with sanitizers and
# R-01 another reference model, so both wait for the qualification.
# With the same defect the neighbor, if one is named, passes.
function(finds_on program name defect row violation)
  add_test(NAME ${name} COMMAND ${program} --defect=${defect} --gtest_filter=${row}*)
  set_tests_properties(${name} PROPERTIES
      PASS_REGULAR_EXPRESSION "FIRST CHECK ${violation} "
      FAIL_REGULAR_EXPRESSION "TRIGGER missing")
  if(ARGN)
    add_test(NAME ${name}.neighbor
        COMMAND ${program} --defect=${defect} --gtest_filter=${ARGN}*)
    set_tests_properties(${name}.neighbor PROPERTIES
        FAIL_REGULAR_EXPRESSION "0 tests from 0")
  endif()
endfunction()
function(finds defect)
  finds_on(rehearse defect.${defect} ${defect} ${ARGN})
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
set_tests_properties(defect.F-113 PROPERTIES ENVIRONMENT "NICT_CHECK_OFF=CHK-LOOP")

# The defects of docs/verification/stage-3.md, part 1. R-03 is M-07 without the mask, and
# waits for the qualification.
function(finds_ring defect)
  finds_on(rehearse_rings defect.rings.${defect} ${defect} ${ARGN})
endfunction()
finds_ring(F-58 W_SET_03.Link "CHK-LOOP . LOP-03" W_SET_03.Neighbor)
finds_ring(F-64 W_RNG_09.Loop "CHK-RESTART . SYS-08" W_RNG_08.)
finds_ring(F-74 W_SET_04.New "CHK-TIME . CCX-04" W_SET_04.Neighbor)
finds_ring(F-93 W_SET_20.Every "CHK-ACK . CCX-06" W_SET_07.)
finds_ring(M-05 W_RNG_01.FullRing "CHK-RING . RNG-10" W_RNG_02.)
finds_ring(M-07 W_SET_07.Generation "CHK-CLASS . CTL-17" W_SET_07.Neighbor)
finds_ring(M-14 W_RNG_07.OneByte "CHK-COUNT . BEH-03" W_RNG_07.Neighbor)
finds_ring(M-17 W_RNG_05.Flags "CHK-NOTIFY . RNG-03" W_RNG_05.Neighbor)
finds_ring(M-45 W_RNG_23.Nothing "CHK-CHAIN . DEV-07" W_RNG_23.NeighborEmpty)
finds_ring(M-60 W_RNG_28.Found "CHK-RING . RNG-10" W_RNG_02.)
finds_ring(M-62 W_RNG_32.LinkDown "CHK-COUNT . BEH-04" W_RNG_32.Neighbor)
finds_ring(M-66 W_VHU_14.Order "CHK-RING . VHU-07" W_RNG_23.Nothing)
finds_ring(M-67 W_VHU_15.OneSecond "CHK-REG . BEH-05" W_VHU_15.NeighborHalf)
# Two ways to apply the second arrival before the pass that the first one makes due.
finds_ring(M-40 W_SET_16.BadHeadAtOneTime "CHK-REG . BEH-01" W_SET_16.NeighborLastHeadAtOneTime)
finds_on(rehearse_rings defect.rings.arrivals_before_the_wake "arrivals before the wake"
    W_SET_16.BadHeadAtOneTime "CHK-REG . BEH-01" W_SET_16.NeighborLastHeadAtOneTime)
# CHK-REG sees the wrong TBL_OLDEST at once. The row shows the damage behind it.
set_tests_properties(defect.rings.M-07 defect.rings.M-07.neighbor PROPERTIES
    ENVIRONMENT "NICT_CHECK_OFF=CHK-REG")

# The defects of docs/verification/stage-3.md, part 2. R-04 is a
# sample of life_sample_test.cpp.
function(finds_life defect)
  string(REPLACE " " "_" name ${defect})
  finds_on(rehearse_life defect.life.${name} ${defect} ${ARGN})
endfunction()
finds_life(F-09 W_RAC_06.WaitsBehind "CHK-ACK . CCX-03" W_RAC_06.NeighborCommand)
finds_life(F-12 W_LOP_10.Deadline "CHK-QUEUE . QRC-01" W_LOP_10.Neighbor)
finds_life(F-14 W_QUE_02.EndsBefore "CHK-QUEUE . QRC-01" W_QUE_16.NeighborOff)
finds_life(F-15 W_RST_02.HeldBehind "CHK-BANK . HRS-01" W_RST_02.NeighborNoFrame)
finds_life(F-16 W_RAC_14.BothAtOnce "CHK-BANK . HRS-01" W_RAC_10.NeighborNoReset)
finds_life(F-17 W_RST_01.EveryField "CHK-BANK . RST-03" W_RST_01.Neighbor)
finds_life(F-18 W_QUE_01.Three "CHK-RATE . QRC-04" W_CTL_01.Worked)
finds_life(F-55 W_RST_06.Enable "CHK-TIME . LOP-05" W_RST_06.NeighborOne)
finds_life(F-88 W_QUE_01.Three "CHK-RATE . QRC-04" W_CTL_01.Worked)
finds_life(F-92 W_RAC_10.EveryState "CHK-QUEUE . QRC-01" W_RAC_10.NeighborNoReset)
finds_life(F-94 W_QUE_06.Enabled "CHK-QUEUE . QRC-01" W_RAC_18.EnableAfter)
finds_life(F-107 W_QUE_20.Status "CHK-ACK . CCX-03" W_QUE_20.Neighbor)
finds_life(M-02 W_QUE_02.EndsBefore "CHK-NOTIFY . COA-05" W_QUE_05.StuckChain)
finds_life(M-03 W_RAC_04.EndsBehind "CHK-DMA . RNG-05" W_RAC_04.Neighbor)
finds_life(M-06 W_RAC_11.ResetFirst "CHK-REG . possible values" W_RAC_10.NeighborNoReset)
finds_life(M-10 W_RAC_03.StopFirst "CHK-CHAIN . DEV-11" W_QUE_02.EndsBefore)
finds_life(M-11 W_RAC_21.Recovery "CHK-CHAIN . DEV-11" W_QUE_20.Neighbor)
finds_life(M-30 W_RST_03.OneQueue "CHK-REG . DEV-04" W_RST_03.NeighborAll)
finds_life(M-31 W_RAC_01.NewChain "CHK-CHAIN . QUE-06" W_RAC_01.FiveChains)
finds_life(M-37 W_QUE_16.OffAndOn "CHK-REG . DEV-04" W_CTL_01.Worked)
finds_life(M-38 W_QUE_09.Pair/StopInHalted "CHK-REG . DEV-04" W_QUE_09.Pair/NeighborStopInRun)
finds_life(M-39 W_RAC_01.FiveChains "CHK-REG . register contents" W_RAC_02.NeverEnds)
finds_life(M-48 W_QUE_20.Status "CHK-COUNT . queue registers" W_QUE_02.EndsBefore)
finds_life(M-55 W_RST_08.DriverReload "CHK-NOTIFY . HIF-04" W_RST_03.NeighborAll)
finds_life(M-61 W_RNG_31.Resume "CHK-COUNT . DEV-08" W_RNG_31.NeighborStart)
finds_life(M-63 W_RAC_01.Frames "CHK-COUNT . BEH-03" W_RAC_01.FiveChains)
finds_life(M-65 W_RNG_33.FirstChain "CHK-RING . DEV-07" W_RNG_33.Neighbor)
finds_life(R-06 W_QUE_05.StuckChain "CHK-HARNESS . R-06" W_RAC_01.NeighborNothing)
# What a stimulus makes due just before an access comes before it (BEH-01).
finds_life("completion behind the access" W_RAC_10.StoppingEndsAt "CHK-DMA . DEV-10"
    W_RAC_10.StoppingEndsBefore)
# A stimulus must not depend on the place of a read in its pass.
finds_life("late recovery" W_QUE_22.One "CHK-QUEUE . QRC-01" W_QUE_22.Neighbor)
add_test(NAME freedom.life.ages_behind_the_states
    COMMAND rehearse_life "--freedom=ages behind the states" --gtest_filter=W_QUE_22.*)
set_tests_properties(freedom.life.ages_behind_the_states PROPERTIES
    FAIL_REGULAR_EXPRESSION "0 tests from 0")
# CHK-RING sees the wrong index, or the look at the ring, before the chain is late or there.
set_tests_properties(defect.life.M-11 defect.life.M-11.neighbor
    defect.life.M-31 defect.life.M-31.neighbor PROPERTIES
    ENVIRONMENT "NICT_CHECK_OFF=CHK-RING")
# A chain that sticks while the host wants the queue to run.
finds_life(F-13 W_QUE_07.Enabled "CHK-TIME . QRC-03" W_QUE_06.Neighbor)
# CHK-QUEUE misses the command at once. The row shows that the time is seen as well.
set_tests_properties(defect.life.F-13 defect.life.F-13.neighbor PROPERTIES
    ENVIRONMENT "NICT_CHECK_OFF=CHK-QUEUE")

# The defects of docs/verification/stage-3.md, part 3.
function(finds_coalescing defect row violation)
  string(REPLACE " " "_" name ${defect})
  finds_on(rehearse_coalescing defect.coalescing.${name} ${defect} ${row} ${violation} ${ARGN})
endfunction()
finds_coalescing(M-49 W_RAC_16.Recovery "CHK-NOTIFY . COA-05" W_RAC_16.NeighborReset)
finds_coalescing(M-53 */W_RAC_05.StopBeforeTheTime "CHK-NOTIFY . COA-05" */W_COA_08.Stop)
finds_coalescing(M-54 */W_COA_10.CountWithout "CHK-NOTIFY . RNG-03" */W_COA_10.Neighbor)
# The other mistakes that the page names, each with the row that is made for it.
finds_coalescing(M-01 */W_COA_01.NeighborFourthChain "CHK-NOTIFY . RNG-03" */W_COA_01.Three)
finds_coalescing(M-02 */W_COA_08.Stop "CHK-NOTIFY . COA-05" */W_COA_08.NeighborReset)
finds_coalescing(M-13 */W_COA_04.SmallerNumber "CHK-NOTIFY . COA-03" */W_COA_01.Three)
finds_coalescing(M-29 */W_COA_03.EitherValueIsZero "CHK-NOTIFY . COA-01" */W_COA_03.Neighbor)
finds_coalescing("a time of 32 bits" */W_COA_06.LongestTime "CHK-NOTIFY . COA-02" */W_COA_02.)
finds_coalescing("timer before the used index" */W_COA_02.ChainAtTheEnd "CHK-NOTIFY . BEH-01"
    */W_COA_02.Neighbor)
finds_coalescing("coalescing of the control queue" W_COA_09. "CHK-NOTIFY . COA-01" W_SET_08.)
