// ============================================================================
// saturn_sdk/src/vdp1.c - VDP1 Implementation
// ============================================================================
#include "saturn_vdp1.h"

void vdp1_init(void) {
    // Draw nothing while the memory is cleared
    VDP1_PTMR = 0x0000;

    // Set TV mode to normal: 16-bit frame buffer
    VDP1_TVMR = 0x0000;

    // Show the other frame buffer every 1/60 second, and erase the one that was shown
    VDP1_FBCR = 0x0000;

    // What is erased, and with what: all of 320x224. x counts in 8 pixels.
    VDP1_EWDR = 0x0000;
    VDP1_EWLR = (0 << 9) | 0;
    VDP1_EWRR = ((320 / 8) << 9) | 223;

    // Clear VRAM, and end the list of commands at its start
    saturn_clear(VDP1_VRAM, 0x80000);
    vdp1_get_command(0)->ctrl = VDP1_CTRL_END;

    // Draw the list whenever the frame buffers change
    VDP1_PTMR = 0x0002;
}

void vdp1_start(void) {
    VDP1_PTMR = 0x0001;
}

void vdp1_wait_draw_end(void) {
    while ((VDP1_EDSR & 0x0002) == 0) { }
}

VDP1Command* vdp1_get_command(int index) {
    return (VDP1Command*)(VDP1_VRAM + (index * sizeof(VDP1Command)));
}
