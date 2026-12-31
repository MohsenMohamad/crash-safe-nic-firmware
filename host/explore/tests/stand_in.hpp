#pragma once

#include <functional>
#include <vector>

#include "host/explore/subject.hpp"
#include "host/random/tests/stand_in.hpp"
#include "interface/firmware_port.h"

namespace nic::explore {

/// The stand-in card of the random host, with coalescing. `edit` changes its list of varying
/// words, as if the firmware had declared a wrong one.
[[nodiscard]] MakeSubject stand_in(
    random::Flaw flaw, const std::function<void(std::vector<firmware_word>&)>& edit = {});

}  // namespace nic::explore
