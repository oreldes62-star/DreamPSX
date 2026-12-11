#include <kos.h>

#include <stdio.h>

/*
 * Minimal Dreamcast startup isolation test.
 *
 * Deliberately excludes all DreamPSX/PS1 code, AICA streaming, Maple input,
 * disc filesystem access, and video mode changes. Its only purpose is to
 * prove that the CDI bootstrap enters a tiny KallistiOS SH-4 application.
 */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    dbgio_dev_select("fb");
    printf("\nDreamPSX STARTUP DIAGNOSTIC\n");
    printf("MARK 1: entered SH-4 main()\n");
    printf("MARK 2: KallistiOS framebuffer debug output selected\n");
    printf("PS1 core: NOT INITIALIZED\n");
    printf("AICA audio: NOT INITIALIZED\n");
    printf("Maple input: NOT INITIALIZED\n");
    printf("Disc filesystem: NOT ACCESSED\n");
    printf("If this screen remains visible, the basic CDI boot path works.\n");

    for (;;) {
        thd_sleep(2000);
        printf("HEARTBEAT: SH-4 main loop alive\n");
    }

    return 0;
}
