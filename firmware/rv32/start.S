/* The first instruction after every CPU start. RAM keeps its contents over a CPU
 * restart and is not cleared here: firmware_start relies on nothing in it, and
 * image.ld refuses data that would need its initial value again. */
    .section .text.start, "ax"
    .globl _start
    .type _start, @function
_start:
    la sp, stack_top
    j run
    .size _start, . - _start
