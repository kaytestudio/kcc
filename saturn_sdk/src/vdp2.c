// ============================================================================
// saturn_sdk/src/vdp2.c - VDP2 Implementation
// ============================================================================
#include "saturn_vdp2.h"

// The register can't be read, so this is what was written last
static uint16_t backgrounds;

void vdp2_init(void) {
    // Display off, and everything after it to a known state
    VDP2_TVMD = 0x0000;
    VDP2_EXTEN = 0x0000;
    for (int offset = 0x00E; offset < 0x120; offset += 2) VDP2_REG(offset) = 0;

    // VRAM control: both halves in two banks, and 1024 colors of 16 bits
    VDP2_RAMCTL = 0x0300;

    // No reads for backgrounds, whose patterns depend on how they are used
    for (int i = 0; i < 8; i++) VDP2_CYC(i) = 0xFFFF;

    // Disable all backgrounds initially
    backgrounds = 0;
    VDP2_BGON = 0;

    // One pixel of a background for each on the screen
    VDP2_ZMXIN0 = 1;
    VDP2_ZMYIN0 = 1;
    VDP2_ZMXIN1 = 1;
    VDP2_ZMYIN1 = 1;

    // Sprites in front, then NBG0, NBG1, NBG2, NBG3 and RBG0
    for (int i = 0; i < 4; i++) VDP2_REG(0x0F0 + i * 2) = 0x0606;
    VDP2_PRINA = 0x0405;
    VDP2_PRINB = 0x0203;
    VDP2_PRIR = 0x0001;

    // Pixels of VDP1 with the highest bit set are colors, and not numbers of one
    VDP2_SPCTL = 0x0020;

    // Clear VRAM and CRAM
    saturn_clear(VDP2_VRAM, 0x80000);
    saturn_clear(VDP2_CRAM, 0x1000);

    vdp2_set_back_color(0);

    // Display on: 320x224, non-interlace
    VDP2_TVMD = 0x8000;
}

void vdp2_set_back_color(uint16_t color) {
    *(volatile uint16_t *)(VDP2_VRAM + 0x7FFFE) = color;
    VDP2_BKTAU = 0x7FFFE / 2 >> 16;
    VDP2_BKTAL = 0x7FFFE / 2 & 0xFFFF;
}

void vdp2_enable_bg(uint16_t bg_mask) {
    backgrounds |= bg_mask;
    VDP2_BGON = backgrounds;
}

void vdp2_disable_bg(uint16_t bg_mask) {
    backgrounds &= ~bg_mask;
    VDP2_BGON = backgrounds;
}

void vdp2_set_scroll(int bg, int x, int y) {
    uint16_t x_whole = (x >> 16) & 0x07FF, x_part = x & 0xFF00;
    uint16_t y_whole = (y >> 16) & 0x07FF, y_part = y & 0xFF00;
    switch (bg) {
    case 0:  // NBG0
        VDP2_SCXIN0 = x_whole;
        VDP2_SCXDN0 = x_part;
        VDP2_SCYIN0 = y_whole;
        VDP2_SCYDN0 = y_part;
        break;
    case 1:  // NBG1
        VDP2_SCXIN1 = x_whole;
        VDP2_SCXDN1 = x_part;
        VDP2_SCYIN1 = y_whole;
        VDP2_SCYDN1 = y_part;
        break;
    case 2:  // NBG2
        VDP2_SCXN2 = x_whole;
        VDP2_SCYN2 = y_whole;
        break;
    case 3:  // NBG3
        VDP2_SCXN3 = x_whole;
        VDP2_SCYN3 = y_whole;
        break;
    }
}
