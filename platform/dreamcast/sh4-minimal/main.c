#include <kos.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    dbgio_dev_select("fb");
    vid_set_mode(DM_320x240, PM_RGB565);
    printf("DreamPSX SH-4 minimal boot test\\n");
    printf("KallistiOS startup: OK\\n");
    printf("No PS1 core, DMA, GPU emulation or audio is started.\\n");

    for (;;) {
        vid_waitvbl();
        thd_sleep(16);
    }
    return 0;
}
