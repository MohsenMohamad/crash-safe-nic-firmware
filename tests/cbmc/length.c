#include <stdint.h>

#include "interface/firmware_units.h"
#include "tests/cbmc/cbmc.h"

/* ctrl_mac_table_fits, for any two counts and every length of the data. */

enum : uint32_t { LONGEST_DATA = 4094 };

void check(void);
void check(void) {
    const uint32_t unicast = nondet_u32();
    const uint32_t multicast = nondet_u32();
    const uint32_t data_length = nondet_u32();
    __CPROVER_assume(data_length <= LONGEST_DATA);
    const uint64_t exact = 8 + (6 * ((uint64_t)unicast + (uint64_t)multicast));
    const bool fits = ctrl_mac_table_fits(unicast, multicast, data_length);
    __CPROVER_assert(fits == (data_length == exact), "the length is exact");
}
