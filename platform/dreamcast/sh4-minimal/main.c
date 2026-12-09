#include <kos.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    /* Stage 0: initialize only the KallistiOS framebuffer console.
     * Deliberately avoid vblank waits, sleeps, semaphores, audio callbacks,
     * Maple polling and every DreamPSX subsystem. This provides a baseline
     * to compare against the VBlank and scheduler-sleep test executables.
     */
    vid_set_mode(DM_320x240, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DreamPSX SH-4 non-blocking boot test\n");
    printf("KallistiOS startup + framebuffer: OK\n");
    printf("No waits, sleeps, interrupts, audio or PS1 core.\n");
    printf("CPU is intentionally spinning in the main thread.\n");

    /* Keep the process alive without entering a blocking KOS primitive. */
    for (;;) {
        __asm__ volatile ("nop");
    }
    return 0;
}
