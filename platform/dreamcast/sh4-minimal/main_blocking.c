#include <kos.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    vid_set_mode(DM_320x240, PM_RGB565);
    dbgio_dev_select("fb");
    printf("DreamPSX SH-4 blocking boot test\n");
    printf("KallistiOS framebuffer: OK\n");
    printf("Next: vid_waitvbl + thd_sleep(16)\n");

    for (;;) {
        vid_waitvbl();
        thd_sleep(16);
    }
    return 0;
}
