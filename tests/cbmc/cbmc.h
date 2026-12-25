#pragma once

/* What the bounded checks use of CBMC, declared for the compilers that read them too. */

#include <stdint.h>

#ifndef __CPROVER__
// NOLINTBEGIN(bugprone-reserved-identifier, cert-dcl37-c, cert-dcl51-cpp): the names are given by
// CBMC.
void __CPROVER_assume(bool condition);
void __CPROVER_assert(bool condition, const char* text);
// NOLINTEND(bugprone-reserved-identifier, cert-dcl37-c, cert-dcl51-cpp)
#endif

/* CBMC lets a function without a body, whose name starts like this, return any value. */
bool nondet_bool(void);
uint8_t nondet_u8(void);
uint32_t nondet_u32(void);
uint64_t nondet_u64(void);
