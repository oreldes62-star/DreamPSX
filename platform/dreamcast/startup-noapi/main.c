/* Bare SH-4 entrypoint diagnostic: no KOS API, video, debug I/O, or threads. */
int main(void)
{
    for (;;) {
        __asm__ volatile ("nop");
    }
    return 0;
}
