/* DreamPSX Dreamcast video probe: visible proof of SH-4 entry and framebuffer output. */
#include <kos.h>
#include <dc/video.h>
#include <dc/biosfont.h>

/* Keep this probe independent from the PS1 core and audio stack. */
int main(void)
{
    vid_set_mode(DM_640x480, PM_RGB565);
    vid_clear(0, 0, 0);

    bfont_draw_str((uint16 *)vram_s + (24 * 640), 640, 1,
                   "DREAMPSX VIDEO PROBE");
    bfont_draw_str((uint16 *)vram_s + (48 * 640), 640, 1,
                   "SH-4 ENTRY: OK");
    bfont_draw_str((uint16 *)vram_s + (72 * 640), 640, 1,
                   "FRAMEBUFFER: OK");
    bfont_draw_str((uint16 *)vram_s + (96 * 640), 640, 1,
                   "VIDEO MODE: RGB565");

    for (;;) {
        vid_waitvbl();
    }
    return 0;
}
