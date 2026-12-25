# Writes the commit of the source into HEADER, with a `+` if there are local changes. It
# runs in every build, and the file changes only if the commit does.
set(commit unknown)
set(git git -c safe.directory=${SOURCE} -C ${SOURCE})
execute_process(COMMAND ${git} rev-parse HEAD
    OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
execute_process(COMMAND ${git} status --porcelain
    OUTPUT_VARIABLE changes OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE unclear)
if(failed EQUAL 0 AND unclear EQUAL 0)
    set(commit ${head})
    if(NOT changes STREQUAL "")
        string(APPEND commit "+")
    endif()
endif()
file(CONFIGURE OUTPUT ${HEADER} CONTENT [[#pragma once

#include <string_view>

namespace nic::random {

inline constexpr std::string_view kCommit = "@commit@";

}  // namespace nic::random
]] @ONLY)
