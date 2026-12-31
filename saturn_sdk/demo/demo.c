// A small program for the Sega Saturn: shows a text from the disc, and a square
// that the control pad moves. A makes a sound.
#include "saturn.h"
#include "saturn_cd.h"
#include "saturn_scsp.h"
#include "saturn_smpc.h"
#include "saturn_vdp1.h"
#include "saturn_vdp2.h"

#define WIDTH       320
#define HEIGHT      224
#define SIDE        24
#define FONT        (VDP1_VRAM + 0x10000)   // after the drawing commands
#define SQUARE      2                       // the command that draws it
#define SOUND       0x1000                  // in the sound memory

#define CALCULATE   0x0080      // ignore the codes that end a row early
#define COLOR_16BIT (5 << 3)

// 5 columns for each character from ' ' to 'Z', with the lowest bit on top
static const uint8_t font[][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, {0x00, 0x00, 0x5F, 0x00, 0x00}, {0x00, 0x07, 0x00, 0x07, 0x00}, {0x14, 0x7F, 0x14, 0x7F, 0x14},
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, {0x23, 0x13, 0x08, 0x64, 0x62}, {0x36, 0x49, 0x55, 0x22, 0x50}, {0x00, 0x05, 0x03, 0x00, 0x00},
    {0x00, 0x1C, 0x22, 0x41, 0x00}, {0x00, 0x41, 0x22, 0x1C, 0x00}, {0x14, 0x08, 0x3E, 0x08, 0x14}, {0x08, 0x08, 0x3E, 0x08, 0x08},
    {0x00, 0x50, 0x30, 0x00, 0x00}, {0x08, 0x08, 0x08, 0x08, 0x08}, {0x00, 0x60, 0x60, 0x00, 0x00}, {0x20, 0x10, 0x08, 0x04, 0x02},
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00}, {0x42, 0x61, 0x51, 0x49, 0x46}, {0x21, 0x41, 0x45, 0x4B, 0x31},
    {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39}, {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03},
    {0x36, 0x49, 0x49, 0x49, 0x36}, {0x06, 0x49, 0x49, 0x29, 0x1E}, {0x00, 0x36, 0x36, 0x00, 0x00}, {0x00, 0x56, 0x36, 0x00, 0x00},
    {0x08, 0x14, 0x22, 0x41, 0x00}, {0x14, 0x14, 0x14, 0x14, 0x14}, {0x00, 0x41, 0x22, 0x14, 0x08}, {0x02, 0x01, 0x51, 0x09, 0x06},
    {0x32, 0x49, 0x79, 0x41, 0x3E}, {0x7E, 0x11, 0x11, 0x11, 0x7E}, {0x7F, 0x49, 0x49, 0x49, 0x36}, {0x3E, 0x41, 0x41, 0x41, 0x22},
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, {0x7F, 0x49, 0x49, 0x49, 0x41}, {0x7F, 0x09, 0x09, 0x09, 0x01}, {0x3E, 0x41, 0x49, 0x49, 0x7A},
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, {0x00, 0x41, 0x7F, 0x41, 0x00}, {0x20, 0x40, 0x41, 0x3F, 0x01}, {0x7F, 0x08, 0x14, 0x22, 0x41},
    {0x7F, 0x40, 0x40, 0x40, 0x40}, {0x7F, 0x02, 0x0C, 0x02, 0x7F}, {0x7F, 0x04, 0x08, 0x10, 0x7F}, {0x3E, 0x41, 0x41, 0x41, 0x3E},
    {0x7F, 0x09, 0x09, 0x09, 0x06}, {0x3E, 0x41, 0x51, 0x21, 0x5E}, {0x7F, 0x09, 0x19, 0x29, 0x46}, {0x46, 0x49, 0x49, 0x49, 0x31},
    {0x01, 0x01, 0x7F, 0x01, 0x01}, {0x3F, 0x40, 0x40, 0x40, 0x3F}, {0x1F, 0x20, 0x40, 0x20, 0x1F}, {0x3F, 0x40, 0x38, 0x40, 0x3F},
    {0x63, 0x14, 0x08, 0x14, 0x63}, {0x07, 0x08, 0x70, 0x08, 0x07}, {0x61, 0x51, 0x49, 0x45, 0x43}};

static int commands = 1;        // the first one is written last

static VDP1Command *add_command(int type) {
    VDP1Command *command = vdp1_get_command(commands++);
    command->ctrl = type;
    command->link = 0;
    command->pmod = CALCULATE;
    return command;
}

// Each character is a picture of 8x8 pixels of 16 bits. 0 is transparent.
static void load_font(void) {
    volatile uint16_t *to = (volatile uint16_t *)FONT;
    for (int c = 0; c < (int)(sizeof(font) / sizeof(font[0])); c++) {
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) *to++ = x < 5 && font[c][x] >> y & 1 ? SATURN_RGB(31, 31, 31) : 0;
        }
    }
}

static void draw_text(int left, int y, const char *text) {
    int x = left;
    for (; *text; text++) {
        char c = *text >= 'a' && *text <= 'z' ? *text - 'a' + 'A' : *text;
        if (c == '\n') {
            x = left;
            y += 12;
        }
        if (c < ' ') continue;
        if (c > ' ' && c <= 'Z') {
            VDP1Command *command = add_command(VDP1_NORMAL_SPRITE);
            command->pmod = CALCULATE | COLOR_16BIT;
            command->srca = (FONT + (c - ' ') * 128 - VDP1_VRAM) / 8;
            command->size = 8 / 8 << 8 | 8;
            command->xa = x;
            command->ya = y;
        }
        x += 7;
    }
}

static void place_square(int x, int y, uint16_t color) {
    VDP1Command *square = vdp1_get_command(SQUARE);
    square->colr = color;
    square->xa = square->xd = x;
    square->xb = square->xc = x + SIDE - 1;
    square->ya = square->yb = y;
    square->yc = square->yd = y + SIDE - 1;
}

static void load_sound(void) {
    static uint8_t wave[64];
    for (int i = 0; i < 64; i++) wave[i] = i < 32 ? 40 : (uint8_t)-40;
    scsp_load_sample(SOUND, wave, sizeof(wave));
    ScspSlot slot = {0};
    slot.start_addr = SOUND;
    slot.loop_end = 64;
    slot.total_level = 255;
    slot.attack_rate = 31;
    slot.release_rate = 20;
    slot.loop_enable = true;
    slot.is_8bit = true;
    scsp_set_slot(0, &slot);
}

// The file, or why it can't be read
static const char *read_text(const char *name) {
    static char text[401];
    CDFileInfo info;
    uint32_t size;
    if (!cd_init() || !cd_get_file_info(name, &info)) return cd_get_error_string(cd_get_last_error());
    if (info.size >= sizeof(text)) return "The text is too long";
    if (!cd_read_file(name, text, &size)) return cd_get_error_string(cd_get_last_error());
    text[size] = 0;
    return text;
}

int main(void) {
    vdp2_set_back_color(SATURN_RGB(2, 4, 12));
    load_font();
    load_sound();

    add_command(VDP1_LOCAL_COORD);
    add_command(VDP1_POLYGON);
    int x = (WIDTH - SIDE) / 2, y = 150;
    place_square(x, y, SATURN_RGB(31, 20, 4));
    draw_text(24, 24, "KCC ON THE SEGA SATURN");
    draw_text(24, 48, read_text("HELLO.TXT"));
    draw_text(24, 200, "PAD: MOVE    A: SOUND");
    add_command(VDP1_CTRL_END);
    // Until now this was the end of the list
    VDP1Command *clip = vdp1_get_command(0);
    clip->xc = WIDTH - 1;
    clip->yc = HEIGHT - 1;
    clip->ctrl = VDP1_SYSTEM_CLIP;

    uint16_t before = 0;
    for (;;) {
        uint16_t pad = smpc_read_pad();
        if (pad & SMPC_PAD_LEFT && x > 0) x--;
        if (pad & SMPC_PAD_RIGHT && x < WIDTH - SIDE) x++;
        if (pad & SMPC_PAD_UP && y > 0) y--;
        if (pad & SMPC_PAD_DOWN && y < HEIGHT - SIDE) y++;
        if (pad & ~before & SMPC_PAD_A) scsp_key_on(0);
        if (before & ~pad & SMPC_PAD_A) scsp_key_off(0);
        before = pad;
        saturn_wait_vblank_out();
        saturn_wait_vblank_in();
        place_square(x, y, pad & SMPC_PAD_A ? SATURN_RGB(31, 8, 8) : SATURN_RGB(31, 20, 4));
    }
}
