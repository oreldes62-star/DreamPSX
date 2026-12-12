#include <kos.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    vid_set_mode(DM_640x480, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DreamPSX BOOT PROBE\n");
    printf("KallistiOS booted successfully.\n");
    printf("No PS1 core, CD parser, DMA, GPU or AICA code is loaded.\n");
    printf("If this screen remains visible, the CDI boot chain works.\n");

    for (;;) {
        thd_sleep(1000);
        printf("BOOT PROBE: alive\n");
    }
}
