OUTPUT_FORMAT("elf32-shl", "elf32-shl", "elf32-shl")
OUTPUT_ARCH(sh)
ENTRY(_start)

PHDRS
{
    text PT_LOAD FLAGS(5);
}

SECTIONS
{
    . = 0x8c010000;
    .text :
    {
        KEEP(*(.text.start))
        *(.text .text.*)
    } :text
    .rodata :
    {
        *(.rodata .rodata.*)
    } :text
    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame.*)
    }
}
