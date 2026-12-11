/* Minimal SH-4 entrypoint: deliberately bypasses KallistiOS startup. */
    .section .text.start,"ax"
    .align  2
    .global _start
    .type   _start,@function
_start:
1:
    nop
    bra     1b
    nop
    .size _start,.-_start
