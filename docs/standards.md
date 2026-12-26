# Engineering standards

These rules apply to every change. The column *From* names the
[stage](plan.md) in which a rule starts to block. Versions are in the
[toolchain](toolchain.md) and jobs in [automation](automation.md).

## Firmware

| Rule | Checked by | From |
| --- | --- | ---: |
| All mutable state in one structure. No heap, recursion or variable-length arrays | L0 checks, compiler | 1 |
| Only `hal` touches device addresses, one access per statement | L0 lint | 1 |
| A module calls only modules above it in the [module table](spec/firmware.md#structure) | L0 call graph | 1 |
| A handler never waits, and a pass stays within 256 device accesses | Observer in the device model | 1 |
| A pass stays within its [computing time](spec/firmware.md#computing-time) | Job `rv32` | Follow-up of 2 |
| Host data is copied once, then the copy is checked and used | Read counter of the command window | 2 |
| Cognitive complexity of a function is at most 25 | clang-tidy | 1 |
| A comment gives the reason or the rule ID, not a description of the code | Review | 1 |

MISRA C:2025 and CERT C are used as guides. The project does not claim
compliance: MISRA C:2025 covers C up to C18, and this firmware is C23. The
[adopted rules](#adopted-rules-for-c) have one tool each. Every exception in the
code has a written reason.

## Adopted rules for C

The rules are in the words of this project. The numbers are those of MISRA C:2025,
with D for a directive, and of CERT C. A check runs in this place:

| Tool | Runs in |
| --- | --- |
| GCC | Job `gcc`, with the [flags](toolchain.md#compiler-flags) of the firmware. `-Wanalyzer` in job `static` |
| clang-tidy | Jobs `tidy-<n>` |
| cppcheck | Job `static`. Its names carry the year 2012, and the rules in this list have the same number in both editions |
| static | Job `static`, by the ID of the check |

| Rule | MISRA C | CERT C | Checked by |
| --- | --- | --- | --- |
| No code that cannot run | 2.1 | MSC12 | cppcheck `unreachableCode` |
| No expression without effect | 2.2 | MSC12 | GCC `-Wunused-value` |
| No unused parameter | 2.7 | | GCC `-Wunused-parameter` |
| No comment inside a comment | 3.1 | MSC04 | GCC `-Wcomment` |
| An inner name does not hide an outer one | 5.3 | DCL01 | GCC `-Wshadow` |
| No reserved names | | DCL37 | clang-tidy `bugprone-reserved-identifier` |
| No octal constants | 7.1 | DCL18 | cppcheck `misra-c2012-7.1` |
| Unsigned constants end in `U` | 7.2 | | cppcheck `misra-c2012-7.2` |
| A string literal is only bound to a pointer to `const` | 7.4 | STR05 | cppcheck `misra-c2012-7.4` |
| Prototypes name their parameters | 8.2 | | clang-tidy `readability-named-parameter` |
| A function has a declaration before its definition, or is `static` | 8.4 | DCL15 | GCC `-Wmissing-prototypes` |
| Values of an enumeration are all given or all implied | 8.12 | INT09 | clang-tidy `cert-int09-c` |
| A pointer to data that is only read points to `const` | 8.13 | DCL13 | clang-tidy `readability-non-const-parameter` |
| No `restrict` | 8.14 | EXP43 | cppcheck `misra-c2012-8.14` |
| Nothing is read before it is set | 9.1 | EXP33 | clang-tidy `clang-analyzer-core.uninitialized.UndefReturn` |
| An array is initialized in full, or with `{0}` | 9.3 | | cppcheck `misra-c2012-9.3` |
| No bit operations on signed values | 10.1 | INT13 | cppcheck `misra-c2012-10.1` |
| No implicit loss of bits | 10.3 | INT31 | GCC `-Wconversion` |
| No implicit mix of signed and unsigned | 10.4 | INT02 | GCC `-Wsign-conversion` |
| An operand is widened before the operation, not its result | 10.8 | INT18 | cppcheck `misra-c2012-10.8` |
| No cast between pointers to different objects | 11.3 | EXP39 | cppcheck `misra-c2012-11.3` |
| No cast that removes `const` or `volatile` | 11.8 | EXP05, EXP32 | cppcheck `misra-c2012-11.8` |
| A shift is smaller than the width of its operand | 12.2 | INT34 | GCC `-Wshift-count-overflow` |
| Parentheses show the precedence | 12.1 | EXP00 | cppcheck `misra-c2012-12.1` |
| No comma operator, one variable in each declaration | 12.3 | | cppcheck `misra-c2012-12.3` |
| `sizeof` is not applied to an array parameter | 12.5 | ARR01 | GCC `-Wsizeof-array-argument` |
| The result does not depend on the order of evaluation | 13.2 | EXP30 | GCC `-Wsequence-point` |
| The value of an assignment is not used | 13.4 | EXP45 | cppcheck `misra-c2012-13.4` |
| No side effect on the right of `&&` and `\|\|` | 13.5 | EXP02 | cppcheck `misra-c2012-13.5` |
| No side effect in `sizeof` | 13.6 | EXP44 | cppcheck `misra-c2012-13.6` |
| Only the header of a `for` loop changes its counter | 14.2 | | cppcheck `misra-c2012-14.2` |
| A condition is not always true or always false | 14.3 | MSC12 | GCC `-Wtype-limits` |
| A condition is a `bool`. A pointer is compared with `NULL` | 14.4, 11.11 | | cppcheck `misra-c2012-14.4` |
| No `goto` | 15.1 | | cppcheck `misra-c2012-15.1` |
| Every body has braces | 15.6 | EXP19 | clang-tidy `readability-braces-around-statements` |
| `if` with `else if` ends with `else` | 15.7 | MSC01 | cppcheck `misra-c2012-15.7` |
| A fall-through is marked | 16.3 | MSC17 | GCC `-Wimplicit-fallthrough` |
| A `switch` has a `default` | 16.4 | MSC01 | cppcheck `misra-c2012-16.4` |
| No variable argument lists | 17.1 | | cppcheck `misra-c2012-17.1` |
| No recursion | 17.2 | | static `W-FWK-03` |
| A function that has a result returns one on every path | 17.4 | MSC37 | GCC `-Wreturn-type` |
| A result is used, or dropped with `(void)` | 17.7 | EXP12 | cppcheck `misra-c2012-17.7` |
| Parameters keep their value | 17.8 | | cppcheck `misra-c2012-17.8` |
| An index stays inside its array | 18.1 | ARR30 | GCC `-Wanalyzer-out-of-bounds` |
| Elements are named by index, not by pointer arithmetic | 18.4 | ARR39 | cppcheck `misra-c2012-18.4` |
| An address does not outlive its object | 18.6 | DCL30 | GCC `-Wreturn-local-addr` |
| No flexible array members | 18.7 | | cppcheck `misra-c2012-18.7` |
| No variable-length arrays | 18.8 | ARR32 | GCC `-Wvla` |
| No `union` | 19.2 | | cppcheck `misra-c2012-19.2` |
| Macro parameters are in parentheses | 20.7 | PRE01 | clang-tidy `bugprone-macro-parentheses` |
| No undefined names in `#if` | 20.9 | | GCC `-Wundef` |
| No heap | 21.3, D4.12 | | static `W-FWK-03` |
| Structures are not compared with `memcmp` | 21.16 | EXP42 | clang-tidy `bugprone-suspicious-memory-comparison` |
| No division by zero | D4.1 | INT33 | cppcheck `zerodiv` |
| No null pointer is followed | D4.1 | EXP34 | cppcheck `nullPointer` |
| Data from outside is checked before its use | D4.14 | INT04 | Review |
| Unsigned wrap is intended wherever it can happen | D4.1 | INT30 | Review |

Not adopted, and why:

| MISRA C | Reason |
| --- | --- |
| 8.7 | One file does not show who calls a function. The interface headers name the functions with external linkage |
| 11.4 | `hal` turns an address into a pointer. W-FWK-02 keeps this in one module |
| 11.9 | It asks for `NULL`, which this project uses. clang-tidy asks for `nullptr`, so the firmware leaves out `modernize-use-nullptr` |
| 15.5 | An early return keeps the main path flat. MISRA C:2025 no longer expects it |

The firmware also leaves out the clang-tidy check
`clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling`. It rejects
`memcpy` in favour of functions that this toolchain does not have.

cppcheck does not know the constants of an enumeration without a name and with a
fixed type. In an expression with such a constant it can miss a violation. It also
misses an octal constant that ends in `U`, and a comma operator in parentheses.

## Memory order

The firmware never reads or writes rings. The order of memory accesses between
the device and a real guest is handled by the functions of rule VHU-07 in
`adapter/`. They are reviewed by hand, also in the compiled code, because no test
here can show a weak barrier.

## Verification

| Rule | From |
| --- | ---: |
| The [roles](verification/plan.md#independence) are separate, and expected results are frozen first | 1 |
| Each planted defect is caught by its named check, and its legal neighbor passes | 1 |
| Fuzzing runs sequences of operations against the reference model | 2 |
| MC/DC is reported for the firmware. Each gap gets a reason. There is no percentage target | 2 |
| Ten [blind defects](verification/plan.md#blind-defects) after stages 4 and 6 | 4 |
| Mutation testing at the end of a stage or weekly, not for each pull request | 3 |
| Each failure found by fuzzing, mutation or a blind defect adds a permanent check | 2 |

"Every event order" always means every order of the reduced small system.

## Infrastructure

| Rule | From |
| --- | ---: |
| The same command runs locally and in CI, in the same container | 0 |
| One `gate` check blocks a merge. A skipped, missing or empty run is a failure | 0 |
| Workflows have read-only permission by default and are scanned with zizmor | 0 |
| The own runner never serves a public repository | 8 |
| Growth of size or stack needs a written reason | 1 |
| Two firmware builds give identical files | 7 |
| A release has the image, a parts list (SBOM) and a build attestation | 8 |

A bot may propose updates of GitHub Actions and Python packages. Compilers and
test tools follow the [update procedure](toolchain.md#update-procedure).

## Documents

- Each fact has one place. Other files link to it.
- A document states what is true now. History belongs in the decisions.
- A number is a limit, a target or a measurement, and the text says which.
- A report has at most 80 lines, with the results first. Logs stay in CI artifacts.
