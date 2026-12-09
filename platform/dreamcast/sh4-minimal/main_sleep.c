#include <kos.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    vid_set_mode(DM_320x240, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DreamPSX SH-4 scheduler-sleep test\n");
    printf("KallistiOS framebuffer: OK\n");
    printf("Only blocking primitive: thd_sleep(16)\n");

    for (;;) {
        thd_sleep(16);
    }
    return 0;
}
