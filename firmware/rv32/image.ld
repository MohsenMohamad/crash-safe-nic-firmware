/* The CPU RAM of docs/spec/device-interface.md. It holds everything: code,
 * constants, the state structure and the stack. If they do not fit, the linker
 * reports an overflow of the region RAM. */

ENTRY(_start)

MEMORY { RAM (rwx) : ORIGIN = 0x80000000, LENGTH = 128K }

/* The limit of docs/plan.md, "Limits of the RV32 image". The job rv32 compares it
 * with the deepest path of the call graph. */
STACK_SIZE = 4096;

/* Code is never writable and data never executable. */
PHDRS
{
    code PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    .text : { KEEP(*(.text.start)) *(.text .text.*) } > RAM :code
    .rodata : { *(.rodata .rodata.* .srodata .srodata.*) } > RAM :code
    .note.gnu.build-id : { KEEP(*(.note.gnu.build-id)) } > RAM :code

    .data : { *(.data .data.* .sdata .sdata.*) } > RAM :data
    /* A CPU restart does not load the image again, so nobody would restore it. */
    ASSERT(SIZEOF(.data) == 0, "initialized data: the state belongs into firmware_start (FWK-01)")

    /* Nobody clears it: firmware_start writes the whole state. */
    .bss (NOLOAD) : { *(.bss .bss.* .sbss .sbss.* COMMON) } > RAM :data

    .stack (NOLOAD) :
    {
        . = ALIGN(16);
        . += STACK_SIZE;
        stack_top = .;
    } > RAM :data
}
