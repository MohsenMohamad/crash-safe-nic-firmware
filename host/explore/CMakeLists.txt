# The explorer of the small profile. It drives any card behind interface/testbench.hpp, so the
# library needs neither firmware nor device model.
add_library(explorer STATIC
    firmware_words.cpp follower.cpp guest.cpp openings.cpp path.cpp plan.cpp relevant.cpp world.cpp)
target_link_libraries(explorer PUBLIC checks project_flags)

add_subdirectory(tests)
