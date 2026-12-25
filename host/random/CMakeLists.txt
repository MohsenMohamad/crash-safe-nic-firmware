# The random host. It drives any card behind interface/testbench.hpp and lets
# host/checks judge it, so the library needs neither firmware nor device model.

add_library(random_host_parts STATIC
    campaign.cpp commands.cpp frames.cpp generator.cpp player.cpp random.cpp replay.cpp
    shrink.cpp)
target_link_libraries(random_host_parts PUBLIC checks project_flags)

add_subdirectory(tests)
