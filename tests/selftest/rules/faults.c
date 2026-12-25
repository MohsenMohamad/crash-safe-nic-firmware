/* One fault for each check in the list of adopted rules, docs/standards.md. The
 * test cuts this file at the names of the checks. */

// unreachableCode
uint32_t f(uint32_t v) {
    return v;
    v = 2U;
    return v;
}

// -Wunused-value
void f(uint32_t v) { v + 1U; }

// -Wunused-parameter
uint32_t f(uint32_t v, uint32_t w) { return v; }

// -Wcomment
/* a /* b */
extern uint32_t a;

// -Wshadow
uint32_t f(uint32_t v) {
    if (v > 1U) {
        uint32_t v = 2U;
        return v;
    }
    return v;
}

// bugprone-reserved-identifier
uint32_t _Foo(uint32_t a) { return a; }

// misra-c2012-7.1
uint32_t f(void) { return 010; }

// misra-c2012-7.2
uint32_t f(void) { return 0x80000000; }

// misra-c2012-7.4
char* f(void) { return "a"; }

// readability-named-parameter
uint32_t f(uint32_t);
uint32_t f(uint32_t v) { return v; }

// -Wmissing-prototypes
uint32_t f(uint32_t v) { return v; }

// cert-int09-c
enum e { A = 1, B, C = 2 };
enum e f(void) { return B; }

// readability-non-const-parameter
uint32_t f(uint32_t* p) { return *p; }

// misra-c2012-8.14
uint32_t f(const uint32_t* restrict p) { return *p; }

// clang-analyzer-core.uninitialized.UndefReturn
uint32_t f(uint32_t c) {
    uint32_t v;
    if (c > 1U) {
        v = 1U;
    }
    return v;
}

// misra-c2012-9.3
uint32_t f(uint32_t i) {
    const uint32_t a[4] = {1U, 2U};
    return a[i & 3U];
}

// misra-c2012-10.1
uint32_t f(int32_t v) { return (uint32_t)(v >> 2); }

// -Wconversion
uint8_t f(uint32_t v) {
    uint8_t b = v;
    return b;
}

// -Wsign-conversion
uint32_t f(uint32_t v, int32_t w) { return v + w; }

// misra-c2012-10.8
uint32_t f(uint16_t a, uint16_t b) { return (uint32_t)(a + b); }

// misra-c2012-11.3
uint32_t f(uint8_t* p) { return *(uint32_t*)p; }

// misra-c2012-11.8
uint32_t* f(const uint32_t* p) { return (uint32_t*)p; }

// -Wshift-count-overflow
uint32_t f(uint32_t a) { return a << 32U; }

// misra-c2012-12.1
uint32_t f(uint32_t a, uint32_t b) { return a << 2U + b; }

// misra-c2012-12.3
uint32_t f(uint32_t a) {
    uint32_t b = 0U;
    b = a, a = 1U;
    return a + b;
}

// -Wsizeof-array-argument
uint32_t f(const uint32_t a[4]) { return (uint32_t)sizeof(a); }

// -Wsequence-point
uint32_t f(uint32_t a) { return a++ + a; }

// misra-c2012-13.4
uint32_t f(uint32_t a) {
    uint32_t b;
    uint32_t c = (b = a) + 1U;
    return b + c;
}

// misra-c2012-13.5
uint32_t f(uint32_t a) {
    if (a > 1U && a++ > 3U) {
        return 1U;
    }
    return a;
}

// misra-c2012-13.6
uint32_t f(uint32_t a) { return (uint32_t)sizeof(a++) + a; }

// misra-c2012-14.2
uint32_t f(uint32_t a) {
    uint32_t s = 0;
    for (uint32_t i = 0; i < 4U; ++i) {
        i += a;
        s += i;
    }
    return s;
}

// -Wtype-limits
uint32_t f(uint8_t a) {
    if (a < 256U) {
        return 1U;
    }
    return 0U;
}

// misra-c2012-14.4
uint32_t f(uint32_t a) {
    if (a) {
        return 1U;
    }
    return 0U;
}

// misra-c2012-15.1
uint32_t f(uint32_t a) {
    if (a > 1U) {
        goto end;
    }
    a = 2U;
end:
    return a;
}

// readability-braces-around-statements
uint32_t f(uint32_t a) {
    if (a > 1U) return 1U;
    return 0U;
}

// misra-c2012-15.7
uint32_t f(uint32_t a) {
    uint32_t r = 0;
    if (a > 1U) {
        r = 1U;
    } else if (a > 0U) {
        r = 2U;
    }
    return r;
}

// -Wimplicit-fallthrough
uint32_t f(uint32_t a) {
    uint32_t r = 0;
    switch (a) {
        case 0:
            r = 1U;
        case 1:
            r += 2U;
            break;
        default:
            break;
    }
    return r;
}

// misra-c2012-16.4
uint32_t f(uint32_t a) {
    uint32_t r = 0;
    switch (a) {
        case 0:
            r = 1U;
            break;
        case 1:
            r = 2U;
            break;
    }
    return r;
}

// misra-c2012-17.1
#include <stdarg.h>
uint32_t f(uint32_t a, ...) {
    va_list l;
    va_start(l, a);
    va_end(l);
    return a;
}

// -Wreturn-type
uint32_t f(uint32_t a) {
    if (a > 1U) {
        return 1U;
    }
}

// misra-c2012-17.7
uint32_t g(uint32_t a);
void f(uint32_t a) { g(a); }

// misra-c2012-17.8
uint32_t f(uint32_t a) {
    a = a + 1U;
    return a;
}

// -Wanalyzer-out-of-bounds
uint32_t f(void) {
    uint32_t a[4] = {0U, 1U, 2U, 3U};
    return a[4];
}

// misra-c2012-18.4
uint32_t f(const uint32_t* p) { return *(p + 1); }

// -Wreturn-local-addr
uint32_t* f(void) {
    uint32_t a = 1U;
    return &a;
}

// misra-c2012-18.7
struct s {
    uint32_t n;
    uint32_t a[];
};
uint32_t f(const struct s* p) { return p->n; }

// -Wvla
uint32_t f(uint32_t n) {
    uint32_t a[n];
    a[0] = 1U;
    return a[0];
}

// misra-c2012-19.2
union u {
    uint32_t a;
    uint8_t b[4];
};
uint32_t f(const union u* p) { return p->a; }

// bugprone-macro-parentheses
#define DOUBLE(x) (2U * x)
uint32_t f(uint32_t a) { return DOUBLE(a); }

// -Wundef
#if FOO > 1
extern uint32_t b;
#endif
extern uint32_t a;

// bugprone-suspicious-memory-comparison
#include <string.h>
struct s {
    uint8_t a;
    uint32_t b;
};
bool f(const struct s* p, const struct s* q) { return memcmp(p, q, sizeof(struct s)) == 0; }

// zerodiv
uint32_t f(uint32_t a) {
    uint32_t z = 0U;
    return a / z;
}

// nullPointer
#include <stddef.h>
uint32_t f(uint32_t a) {
    const uint32_t* p = NULL;
    if (a > 1U) {
        p = &a;
    }
    return *p;
}
