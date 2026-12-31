// A small model of a Sega Saturn, to run programs that use the SDK: the SH-2,
// the memory and the registers that the SDK uses. It is stricter than the
// hardware: whatever a real Saturn would ignore or do wrong stops it with an
// error. It draws only what VDP1
// does with 16-bit colors, and makes no sound.
//
// Usage: machine [end of the code, which must not change] <program.bin>
//        machine -d <image.iso> <frames> <picture.ppm>
//                                      starts a disc as emulators without a boot ROM do
//        machine -r2d <program.bin>     runs the programs of tests/sh2, which are for another machine
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOAD_ADDRESS    0x06004000
#define FRAME           60000       // instructions in 1/60 second, fewer than in reality
#define VBLANK          (FRAME * 224 / 263)

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

static u8 low_ram[0x100000], high_ram[0x100000], sound_ram[0x80000], vdp1_ram[0x80000], frame_buffer[0x40000];
static u8 vdp2_ram[0x80000], color_ram[0x1000], smpc[0x80], cpu_registers[0x200];
static u16 scsp[0x800], vdp1[12], vdp2[0x90];
static u32 scu[0x34];
static u8 *other_ram;       // of the other machine
static u32 text_end;

static u32 r[16], pc, pr, sr = 0xF0, gbr, vbr = 0x06000000, mach, macl;
static uint64_t steps;
static bool is_slave, slave_runs, in_dma;

static void stop(const char *format, ...) {
    va_list args;
    va_start(args, format);
    fflush(stdout);
    printf("\nmachine: ");
    vprintf(format, args);
    printf(" (pc %08x, pr %08x)\n", pc, pr);
    va_end(args);
    exit(3);
}

static u32 get(const u8 *from, int size) {
    u32 value = 0;
    for (int i = 0; i < size; i++) value = value << 8 | from[i];
    return value;
}

static void put(u8 *to, int size, u32 value) {
    for (int i = size - 1; i >= 0; i--, value >>= 8) to[i] = (u8)value;
}

// ---------------------------------------------------------------------------
// CD block: a disc with one data track and two audio tracks
// ---------------------------------------------------------------------------

// Or the disc of an image, which has no audio
static u32 data_sectors = 400, audio_sectors = 1000;
#define AUDIO_1         (150 + data_sectors)
#define AUDIO_2         (AUDIO_1 + audio_sectors)
#define DISC_END        (AUDIO_2 + 2 * audio_sectors)

static u8 (*disc)[2048];
static u16 cd_hirq = 1, cd_cr[4];
static int cd_status = 1, cd_sector_size = 2048;
static u32 cd_fad = 150, cd_end;
static bool cd_connected, cd_pending;
static u32 cd_buffer[200];      // FADs of the sectors that were read
static int cd_buffered;
static u8 cd_transfer[2352];
static int cd_transfer_size, cd_transfer_at;
static enum { NOTHING, INFO, SECTOR } cd_transfer_kind;
static uint64_t cd_next_sector;

static int add_record(u8 *to, const char *name, int name_length, u32 sector, u32 size, int flags) {
    int length = (33 + name_length + 1) & ~1;
    memset(to, 0, (size_t)length);
    to[0] = (u8)length;
    for (int i = 0; i < 4; i++) {
        to[2 + i] = (u8)(sector >> 8 * i);
        to[10 + i] = (u8)(size >> 8 * i);
    }
    put(to + 6, 4, sector);
    put(to + 14, 4, size);
    to[25] = (u8)flags;
    to[32] = (u8)name_length;
    memcpy(to + 33, name, (size_t)name_length);
    return length;
}

static u8 file_byte(u32 i) { return (u8)(i * 7 + (i >> 8)); }

static void make_disc(void) {
    disc = calloc(data_sectors, 2048);
    u8 *volume = disc[16];
    memcpy(volume, "\1CD001\1", 7);
    memset(volume + 40, ' ', 32);
    memcpy(volume + 40, "KCC TEST DISC", 13);
    add_record(volume + 156, "\0", 1, 20, 4096, 2);
    // The root has two sectors, and a directory in it
    int at = add_record(disc[20], "\0", 1, 20, 4096, 2);
    at += add_record(disc[20] + at, "\1", 1, 20, 4096, 2);
    at += add_record(disc[20] + at, "HELLO.TXT;1", 11, 30, 13, 0);
    add_record(disc[20] + at, "DATA", 4, 22, 2048, 2);
    add_record(disc[21], "LAST.BIN;1", 10, 40, 5000, 0);
    at = add_record(disc[22], "\0", 1, 22, 2048, 2);
    at += add_record(disc[22] + at, "\1", 1, 20, 4096, 2);
    add_record(disc[22] + at, "LARGE.BIN;1", 11, 50, 300 * 2048, 0);
    memcpy(disc[30], "Hello, disc!\n", 13);
    for (u32 i = 0; i < 300 * 2048; i++) disc[50 + i / 2048][i % 2048] = file_byte(i);
    for (u32 i = 0; i < 5000; i++) disc[40 + i / 2048][i % 2048] = file_byte(i);
}

static void cd_report(int flags) {
    int track = cd_fad < AUDIO_1 ? 1 : cd_fad < AUDIO_2 ? 2 : 3;
    cd_cr[0] = (u16)((cd_status | flags) << 8);
    cd_cr[1] = (u16)((track == 1 ? 0x41 : 0x01) << 8 | track);
    cd_cr[2] = (u16)(0x0100 | cd_fad >> 16);
    cd_cr[3] = (u16)cd_fad;
}

static u8 bcd(u32 value) { return (u8)(value / 10 << 4 | value % 10); }

static void cd_command(void) {
    u32 start = (u32)(cd_cr[0] & 0xFF) << 16 | cd_cr[1], end = (u32)(cd_cr[2] & 0xFF) << 16 | cd_cr[3];
    int command = cd_cr[0] >> 8;
    if (cd_hirq & 1) stop("CD command %02x without clearing CMOK first", command);
    u16 done = 1;
    switch (command) {
        case 0x00: cd_report(0); break;
        case 0x02: {
            memset(cd_transfer, 0xFF, 408);
            put(cd_transfer, 4, 0x41000000 | 150);
            if (audio_sectors) {
                put(cd_transfer + 4, 4, 0x01000000 | AUDIO_1);
                put(cd_transfer + 8, 4, 0x01000000 | AUDIO_2);
            }
            put(cd_transfer + 99 * 4, 4, 0x41010000);
            put(cd_transfer + 100 * 4, 4, audio_sectors ? 0x01030000 : 0x41010000);
            put(cd_transfer + 101 * 4, 4, 0x01000000 | DISC_END);
            cd_transfer_kind = INFO, cd_transfer_size = 408, cd_transfer_at = 0;
            cd_cr[0] = (u16)(cd_status << 8), cd_cr[1] = 204, cd_cr[2] = cd_cr[3] = 0;
            done |= 2;
            break;
        }
        case 0x04: cd_status = cd_status == 6 ? 6 : 1, cd_fad = 150, cd_sector_size = 2048; cd_report(0); done |= 0x40; break;
        case 0x05: cd_status = 6; cd_report(0); done |= 0x20; break;
        case 0x06:
            if (cd_transfer_kind != NOTHING && cd_transfer_at != cd_transfer_size) {
                stop("CD transfer ended after %d of %d bytes", cd_transfer_at, cd_transfer_size);
            }
            cd_cr[0] = (u16)(cd_status << 8), cd_cr[1] = (u16)(cd_transfer_at / 2), cd_cr[2] = cd_cr[3] = 0;
            cd_transfer_kind = NOTHING, cd_transfer_at = cd_transfer_size = 0;
            break;
        case 0x10:
            if (!(start & 0x800000) || !(end & 0x800000)) stop("CD plays from %06x to %06x", start, end);
            cd_fad = start & 0xFFFFF;
            cd_end = cd_fad + (end & 0xFFFFF);
            if (cd_fad < 150 || cd_end > DISC_END || cd_end <= cd_fad) stop("CD plays sectors that don't exist: %u to %u", cd_fad, cd_end);
            cd_status = 3;
            cd_next_sector = steps + 5000;
            cd_report(0);
            break;
        case 0x11:
            if (start & 0x800000) cd_status = 1, cd_fad = start & 0xFFFFF;
            else if (!start) cd_status = 2;
            else stop("CD seeks %06x", start);
            cd_report(0);
            break;
        case 0x20: {
            u32 from = cd_fad < AUDIO_1 ? 150 : cd_fad < AUDIO_2 ? AUDIO_1 : AUDIO_2, in = cd_fad - from;
            u8 q[10] = {cd_fad < AUDIO_1 ? 0x41 : 1, bcd(cd_fad < AUDIO_1 ? 1 : cd_fad < AUDIO_2 ? 2 : 3), 1, bcd(in / 4500), bcd(in / 75 % 60),
                        bcd(in % 75), 0, bcd(cd_fad / 4500), bcd(cd_fad / 75 % 60), bcd(cd_fad % 75)};
            memcpy(cd_transfer, q, 10);
            cd_transfer_kind = INFO, cd_transfer_size = 10, cd_transfer_at = 0;
            cd_cr[0] = (u16)(cd_status << 8), cd_cr[1] = 5, cd_cr[2] = cd_cr[3] = 0;
            done |= 2;
            break;
        }
        case 0x30: cd_connected = cd_cr[2] >> 8 == 0; cd_report(0); done |= 0x40; break;
        case 0x48: cd_buffered = 0, cd_connected = false; cd_report(0); done |= 0x40; break;
        case 0x51: cd_cr[0] = (u16)(cd_status << 8), cd_cr[1] = cd_cr[2] = 0, cd_cr[3] = (u16)cd_buffered; break;
        case 0x60: cd_sector_size = (cd_cr[0] & 0xFF) == 3 ? 2352 : 2048; cd_report(0); done |= 0x40; break;
        case 0x63: {
            if (cd_cr[1] || cd_cr[2] || cd_cr[3] != 1) stop("CD takes sectors %04x %04x %04x", cd_cr[1], cd_cr[2], cd_cr[3]);
            if (!cd_buffered) {
                cd_cr[0] = 0xFF00;
                break;
            }
            u32 sector = cd_buffer[0] - 150;
            int header = cd_sector_size == 2352 ? 16 : 0;
            memset(cd_transfer, 0, sizeof(cd_transfer));
            if (header) memset(cd_transfer + 1, 0xFF, 10);
            if (sector < data_sectors) memcpy(cd_transfer + header, disc[sector], 2048);
            memmove(cd_buffer, cd_buffer + 1, (size_t)--cd_buffered * sizeof(u32));
            cd_transfer_kind = SECTOR, cd_transfer_size = cd_sector_size, cd_transfer_at = 0;
            cd_report(0);
            done |= 0x82;
            break;
        }
        case 0x75: cd_report(0); done |= 0x200; break;
        default: stop("CD command %02x", command);
    }
    cd_hirq |= done;
}

static void cd_run(void) {
    if (cd_status == 3 && steps >= cd_next_sector && cd_buffered < 200) {
        cd_next_sector = steps + 900;
        if (cd_connected && cd_fad < AUDIO_1) {
            cd_buffer[cd_buffered++] = cd_fad;
            cd_hirq |= 4;
        }
        if (++cd_fad >= cd_end) cd_status = 1;
    }
    // Reports come by themselves, but not into a command that is being written
    if (steps % 10000 == 0 && !cd_pending) cd_report(0x20);
}

static u32 cd_read(u32 address, int size) {
    u32 offset = address & 0xFFFFF;
    bool info = offset == 0x98000 && size == 2, data = offset == 0x18000 && size == 4;
    if (info || data) {
        if (cd_transfer_kind != (info ? INFO : SECTOR) || cd_transfer_at >= cd_transfer_size) stop("CD data read where there is none");
        cd_transfer_at += size;
        return get(cd_transfer + cd_transfer_at - size, size);
    }
    if (size != 2) stop("CD register %08x read with %d bytes", address, size);
    if (offset == 0x90008) return cd_hirq;
    if (offset == 0x90024) cd_pending = false;
    if (offset >= 0x90018 && offset <= 0x90024 && offset % 4 == 0) return cd_cr[(offset - 0x90018) / 4];
    stop("CD register %08x read", address);
    return 0;
}

static void cd_write(u32 address, int size, u32 value) {
    u32 offset = address & 0xFFFFF;
    if (size != 2) stop("CD register %08x written with %d bytes", address, size);
    if (offset == 0x90008) {
        cd_hirq &= value;
    } else if (offset >= 0x90018 && offset <= 0x90024 && offset % 4 == 0) {
        cd_pending = true;
        cd_cr[(offset - 0x90018) / 4] = (u16)value;
        if (offset == 0x90024) cd_command();
    } else {
        stop("CD register %08x written", address);
    }
}

// ---------------------------------------------------------------------------
// The other registers
// ---------------------------------------------------------------------------

static u32 load(u32 address, int size);
static void store(u32 address, int size, u32 value);

static uint64_t smpc_done;
static u16 pad = 0xFFF8 & ~0x8400;     // right and A are pressed
static bool sound_cpu_on = true;

static void smpc_command(int command) {
    smpc_done = steps + 300;
    smpc[0x61] = 0x40;
    switch (command) {
        case 0x02: slave_runs = true; break;
        case 0x03: slave_runs = false; break;
        case 0x06: sound_cpu_on = true; break;
        case 0x07: sound_cpu_on = false; break;
        case 0x10: {
            static const u8 status[8] = {0x80, 0x19, 0x95, 0x4B, 0x23, 0x17, 0x08, 0x59};     // Thursday, 23 November
            u8 pads[8] = {0xF1, 0x02, (u8)(pad >> 8), (u8)(pad | 7), 0xF0, 0, 0, 0};
            if (smpc[5] != 0xF0) stop("INTBACK without F0 in IREG2");
            if (!(smpc[1] & 1) && !(smpc[3] & 8)) stop("INTBACK asks for nothing");
            for (int i = 0; i < 8; i++) smpc[0x21 + 2 * i] = smpc[1] & 1 ? status[i] : pads[i];
            if (smpc[1] & 1 && smpc[3] & 8) smpc[0x61] |= 0x20;
            break;
        }
        case 0x16:
            printf("machine: time set to");
            for (int i = 0; i < 7; i++) printf(" %02x", smpc[1 + 2 * i]);
            printf("\n");
            break;
        case 0x19: case 0x1A: break;
        default: stop("SMPC command %02x", command);
    }
}

// Those that wait for the CPU. IST has them too, until the program clears them.
static u32 waiting;

static void raise_interrupt(int number) {
    waiting |= 1u << number;
    scu[0xA4 / 4] |= 1u << number;
}

static void dma(int level) {
    u32 *regs = &scu[level * 8], from = regs[0], to = regs[1], size = regs[2], add = regs[3], mode = regs[5];
    if ((mode & 7) != 7) stop("DMA %d waits for an interrupt", level);
    bool indirect = mode >> 24 & 1, last = !indirect;
    u32 table = to;
    if (size >= (level ? 0x1000u : 0x100000u)) stop("DMA %d of %x bytes", level, size);
    if (!indirect && !size) size = level ? 0x1000 : 0x100000;
    in_dma = true;
    do {
        if (indirect) {
            size = load(table, 4), to = load(table + 4, 4), from = load(table + 8, 4);
            table += 12;
            last = from >> 31;
            from &= 0x07FFFFFF;
        }
        u32 area = to & 0x07FFFFFF, step = add & 7;
        if (area >= 0x06000000 ? step != 2 : step != 1) stop("DMA to %08x with a step of %u", to, step);
        if (!(add & 0x100) && (from & 0x07FFFFFF) != 0x05818000) stop("DMA from %08x without a step", from);
        for (u32 i = 0; i < size; i += 4) {
            u32 value = load(add & 0x100 ? from + i : from, 4);
            for (int j = 0; j < 4 && i + (u32)j < size; j++) {
                // The buses take 16 bits at once
                if (j % 2 == 0) store(to + i + (u32)j, 2, value >> (16 - 8 * j) & 0xFFFF);
            }
        }
    } while (!last);
    in_dma = false;
    raise_interrupt(11 - level);
}

// ---- VDP1: draws its list of commands, which has to come to its end ----

static u16 drawing[224][320];
static bool draws_pictures;

static void draw_pixel(int x, int y, u16 color) {
    if (x >= 0 && x < 320 && y >= 0 && y < 224) drawing[y][x] = color;
}

static int draw_list(void) {
    int count = 0, center_x = 0, center_y = 0;
    memset(drawing, 0, sizeof(drawing));
    for (u32 at = 0; !(get(vdp1_ram + at, 2) & 0x8000); count++) {
        u8 *command = vdp1_ram + at;
        u32 ctrl = get(command, 2), mode = get(command + 4, 2), color = get(command + 6, 2);
        int x[4], y[4];
        for (int i = 0; i < 4; i++) {
            x[i] = (int16_t)get(command + 12 + 4 * i, 2) + center_x;
            y[i] = (int16_t)get(command + 14 + 4 * i, 2) + center_y;
        }
        if (draws_pictures) switch (ctrl & 15) {
            case 0: {
                u32 from = get(command + 8, 2) * 8, size = get(command + 10, 2);
                int width = (int)(size >> 8 & 63) * 8, height = (int)(size & 255);
                if (mode != 0xA8) stop("Sprite with mode %04x", mode);
                for (int i = 0; i < width * height; i++) {
                    u32 pixel = get(vdp1_ram + ((from + 2 * (u32)i) & 0x7FFFF), 2);
                    if (pixel) draw_pixel(x[0] + i % width, y[0] + i / width, (u16)pixel);
                }
                break;
            }
            case 4:
                if (mode != 0x80 || !(color & 0x8000)) stop("Polygon with mode %04x and color %04x", mode, color);
                // Inside is where all sides are on the right
                for (int py = 0; py < 224; py++) for (int px = 0; px < 320; px++) {
                    bool inside = true;
                    for (int i = 0; i < 4; i++) {
                        int next = (i + 1) & 3;
                        inside &= (x[next] - x[i]) * (py - y[i]) - (y[next] - y[i]) * (px - x[i]) >= 0;
                    }
                    if (inside) draw_pixel(px, py, (u16)color);
                }
                break;
            case 9: if (x[2] != 319 || y[2] != 223) stop("Clips to %d, %d", x[2], y[2]); break;
            case 10: center_x = x[0] - center_x, center_y = y[0] - center_y; break;
            default: stop("VDP1 command %x", ctrl);
        }
        if (count > 10000) stop("The list of VDP1 commands has no end");
        at = (ctrl >> 12 & 3) == 1 ? get(command + 2, 2) * 8 : at + 32;
        at &= 0x7FFFF;
    }
    return count;
}

// What the television shows: VDP1's pixels, and the back color around them
static void save_picture(const char *path) {
    if (!(vdp2[0] & 0x8000)) stop("The display is off");
    if (vdp2[0xE0 / 2] != 0x20 || !(vdp2[0xF0 / 2] & 7)) stop("VDP2 does not show the pixels of VDP1");
    if (vdp2[0x20 / 2]) stop("VDP2 shows backgrounds");
    u32 back = get(vdp2_ram + (((u32)(vdp2[0xAC / 2] & 3) << 16 | vdp2[0xAE / 2]) * 2), 2);
    FILE *file = fopen(path, "wb");
    if (!file) stop("Cannot write %s", path);
    fprintf(file, "P6 320 224 255\n");
    for (int i = 0; i < 320 * 224; i++) {
        u32 color = drawing[i / 320][i % 320] ? drawing[i / 320][i % 320] : back;
        for (int j = 0; j < 15; j += 5) fputc((int)((color >> j & 31) * 255 / 31), file);
    }
    fclose(file);
}

static u32 device_read(u32 address, int size) {
    u32 a = address & 0x07FFFFFF;
    if (a >= 0x00100000 && a < 0x00100080) {
        u32 offset = a & 0x7F;
        bool readable = (offset >= 0x21 && offset <= 0x63) || offset == 0x75 || offset == 0x77;
        if (size != 1 || !readable || !(offset & 1)) stop("SMPC register %08x read", address);
        return smpc[offset];
    }
    if (a >= 0x05800000 && a < 0x05900000) return cd_read(a, size);
    if (a >= 0x05B00000 && a < 0x05B01000 && size == 2) return scsp[(a & 0xFFF) / 2];
    if (a >= 0x05D00010 && a < 0x05D00018 && size == 2) return vdp1[(a & 0x1F) / 2];
    if (a >= 0x05F80000 && a < 0x05F8000C && size == 2) {
        u32 at = steps % FRAME;
        if (a == 0x05F80004) return (vdp2[0] & 0x8000) == 0 || at >= VBLANK ? 8 : 0;
        return vdp2[(a & 0x1FF) / 2];
    }
    if (a == 0x05FE00A4 && size == 4) return scu[0xA4 / 4];
    if (a == 0x05FE007C && size == 4) return 0;     // a DMA has always ended
    stop("%d bytes read from %08x", size, address);
    return 0;
}

static void device_write(u32 address, int size, u32 value) {
    u32 a = address & 0x07FFFFFF;
    if (a >= 0x05800000 && a < 0x05900000) {
        cd_write(a, size, value);
    } else if (a >= 0x00100000 && a < 0x00100080 && size == 1 && (a & 1)) {
        u32 offset = a & 0x7F;
        if (offset > 0x1F && offset < 0x63) stop("SMPC register %08x written", address);
        // Bit 6 of IREG0 ends an INTBACK that has more to say, and bit 7 goes on
        if (offset <= 0x1F && smpc_done && !(offset == 1 && value == 0x40)) stop("SMPC register %08x written during a command", address);
        smpc[offset] = (u8)value;
        if (offset == 0x1F) {
            if (!(smpc[0x63] & 1)) stop("SMPC command %02x without setting SF", value);
            smpc_command((int)value);
        }
    } else if (a >= 0x05B00000 && a < 0x05B01000 && size == 2) {
        u32 offset = a & 0xFFF;
        if (offset >= 0x430 && offset < 0x700) stop("SCSP register %08x written", address);
        scsp[offset / 2] = (u16)(offset < 0x400 && offset % 32 == 0 ? value & ~0x1000u : value);
    } else if (a >= 0x05D00000 && a < 0x05D0000E && size == 2) {
        vdp1[(a & 0x1F) / 2] = (u16)value;
        if (a == 0x05D00004 && value) {
            int count = draw_list();
            vdp1[8] = 2;
            if (value == 1) printf("machine: VDP1 draws %d commands\n", count);
        }
    } else if (a >= 0x05F80000 && a < 0x05F80120 && size == 2) {
        vdp2[(a & 0x1FF) / 2] = (u16)value;
    } else if (a >= 0x05FE0000 && a < 0x05FE00D0 && size == 4) {
        u32 offset = a & 0xFF;
        if (offset == 0xA4) {
            scu[0xA4 / 4] &= value;
            waiting &= value;
            return;
        }
        bool known = offset < 0x60 && (offset & 0x1F) < 0x18;
        if (!known && offset != 0xA0 && offset != 0xA8) stop("SCU register %08x written", address);
        scu[offset / 4] = value;
        if (known && (offset & 0x1F) == 0x10 && value == 0x101) dma((int)offset / 0x20);
    } else {
        stop("%d bytes written to %08x", size, address);
    }
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------

static u8 *memory(u32 address, int size, bool writes) {
    if (other_ram) return (address & 0x1F000000) == 0x0C000000 ? other_ram + (address & 0xFFFFFF) : NULL;
    if (address >= 0xFFFFFE00) return cpu_registers + (address - 0xFFFFFE00);
    if (address >= 0x08000000 && (address >> 27) != 4) return NULL;     // with the cache, or from 0x20000000 without
    u32 a = address & 0x07FFFFFF;
    if (a >= 0x06000000 && a < 0x06100000) {
        if (writes && a >= LOAD_ADDRESS && a < text_end) stop("The program writes over itself at %08x", address);
        return high_ram + (a & 0xFFFFF);
    }
    if (a >= 0x00200000 && a < 0x00300000) {
        if (in_dma) stop("DMA uses the low work RAM at %08x", address);
        return low_ram + (a & 0xFFFFF);
    }
    bool is_video = a >= 0x05A00000 && a < 0x05FE0000;
    if (is_video && writes && !(address & 0x20000000) && !in_dma) stop("%08x written through the cache", address);
    if (a >= 0x05A00000 && a < 0x05A80000) {
        if (sound_cpu_on && writes) stop("Sound RAM written while the sound CPU runs");
        return sound_ram + (a & 0x7FFFF);
    }
    if (a >= 0x05C00000 && a < 0x05C80000) return vdp1_ram + (a & 0x7FFFF);
    if (a >= 0x05C80000 && a < 0x05CC0000) return frame_buffer + (a & 0x3FFFF);
    if (a >= 0x05E00000 && a < 0x05E80000) return vdp2_ram + (a & 0x7FFFF);
    if (a >= 0x05F00000 && a < 0x05F01000) {
        if (size == 1) stop("One byte of color RAM used at %08x", address);
        return color_ram + (a & 0xFFF);
    }
    return NULL;
}

static u32 load(u32 address, int size) {
    if (address & (u32)(size - 1)) stop("%d bytes read from %08x, which is not aligned", size, address);
    u8 *at = memory(address, size, false);
    if (at) return get(at, size);
    if (other_ram) {
        if (address == 0xFFE80010) return 0x60;
        stop("%d bytes read from %08x", size, address);
    }
    return device_read(address, size);
}

static void store(u32 address, int size, u32 value) {
    if (address & (u32)(size - 1)) stop("%d bytes written to %08x, which is not aligned", size, address);
    u8 *at = memory(address, size, true);
    if (at) {
        put(at, size, value);
        return;
    }
    // Not in a Saturn: how the test programs print and stop
    if (address == (other_ram ? 0xFFE8000C : 0x2FFF0000) && size == 1) {
        putchar((int)value);
    } else if (address == (other_ram ? 0xA4000030 : 0x2FFF0004)) {
        if (!other_ram) printf("exit %u\n", value);
        exit(other_ram ? 0 : (int)value);
    } else if (!other_ram) {
        device_write(address, size, value);
    } else if (address != 0xFFE80008) {
        stop("%d bytes written to %08x", size, address);
    }
}

// ---------------------------------------------------------------------------
// SH-2
// ---------------------------------------------------------------------------

#define T       (sr & 1)
#define SET_T(x) (sr = (sr & ~1u) | ((x) ? 1u : 0u))

static void step(bool in_slot);
static void interrupt_ends(void);

static void jump(u32 to, bool has_slot) {
    if (has_slot) {
        pc += 2;
        step(true);
    }
    pc = to;
}

static void divide_step(int n, int m) {
    bool old_q = sr >> 8 & 1, divisor_sign = sr >> 9 & 1, q = r[n] >> 31, carry;
    u32 before;
    r[n] = r[n] << 1 | T;
    before = r[n];
    if (old_q == divisor_sign) {
        r[n] -= r[m];
        carry = r[n] > before;
    } else {
        r[n] += r[m];
        carry = r[n] < before;
    }
    q = q ^ carry ^ divisor_sign;
    sr = (sr & ~0x100u) | (u32)q << 8;
    SET_T(q == divisor_sign);
}

static void step(bool in_slot) {
    u32 at = pc, op = load(pc, 2);
    int n = op >> 8 & 15, m = op >> 4 & 15, d = op & 15;
    u32 low = op & 0xFF, value;
    int32_t near = (int8_t)low;
    bool jumps = (op & 0xF000) == 0xA000 || (op & 0xF000) == 0xB000 || (op & 0xF900) == 0x8900 || (op & 0xF00F) == 0x400B ||
                 (op & 0xF0FF) == 0x000B || (op & 0xF0FF) == 0x002B || (op & 0xF0DF) == 0x0003 || (op & 0xFF00) == 0xC300;
    if (in_slot && jumps) stop("Jump in the slot of a jump");
    if (in_slot && ((op & 0xF000) == 0x9000 || (op & 0xF000) == 0xD000 || (op & 0xFF00) == 0xC700)) stop("Address of the program used in a slot");
    pc += 2;
    switch (op >> 12) {
        case 0x0:
            switch (d) {
                case 2: r[n] = m == 0 ? sr : m == 1 ? gbr : vbr; return;
                case 3:
                    value = at + 4 + r[n];
                    if (m == 0) pr = at + 4;
                    pc = at;
                    jump(value, true);
                    return;
                case 4: store(r[0] + r[n], 1, r[m]); return;
                case 5: store(r[0] + r[n], 2, r[m]); return;
                case 6: store(r[0] + r[n], 4, r[m]); return;
                case 7: macl = r[n] * r[m]; return;
                case 8:
                    if (m == 0) SET_T(0);
                    else if (m == 1) SET_T(1);
                    else mach = macl = 0;
                    return;
                case 9:
                    if (m == 1) sr &= ~0x301u;
                    else if (m == 2) r[n] = T;
                    return;
                case 10: r[n] = m == 0 ? mach : m == 1 ? macl : pr; return;
                case 11:
                    if (m == 0) {
                        value = pr;
                        pc = at;
                        jump(value, true);
                    } else if (m == 2) {
                        u32 to = load(r[15], 4), flags = load(r[15] + 4, 4);
                        r[15] += 8;
                        pc = at;
                        jump(to, true);
                        sr = flags & 0x3F3;
                        interrupt_ends();
                    }
                    return;
                case 12: r[n] = (u32)(int8_t)load(r[0] + r[m], 1); return;
                case 13: r[n] = (u32)(int16_t)load(r[0] + r[m], 2); return;
                case 14: r[n] = load(r[0] + r[m], 4); return;
            }
            break;
        case 0x1: store(r[n] + 4 * (u32)d, 4, r[m]); return;
        case 0x2:
            switch (d) {
                case 0: case 1: case 2: store(r[n], 1 << d, r[m]); return;
                case 4: case 5: case 6: value = r[m]; store(r[n] - (1u << (d - 4)), 1 << (d - 4), value); r[n] -= 1u << (d - 4); return;
                case 7: sr = (sr & ~0x301u) | (r[n] >> 31) << 8 | (r[m] >> 31) << 9 | ((r[n] ^ r[m]) >> 31); return;
                case 8: SET_T(!(r[n] & r[m])); return;
                case 9: r[n] &= r[m]; return;
                case 10: r[n] ^= r[m]; return;
                case 11: r[n] |= r[m]; return;
                case 13: r[n] = r[m] << 16 | r[n] >> 16; return;
                case 14: macl = (r[n] & 0xFFFF) * (r[m] & 0xFFFF); return;
                case 15: macl = (u32)((int16_t)r[n] * (int16_t)r[m]); return;
            }
            break;
        case 0x3:
            switch (d) {
                case 0: SET_T(r[n] == r[m]); return;
                case 2: SET_T(r[n] >= r[m]); return;
                case 3: SET_T((int32_t)r[n] >= (int32_t)r[m]); return;
                case 4: divide_step(n, m); return;
                case 5: { uint64_t x = (uint64_t)r[n] * r[m]; mach = (u32)(x >> 32), macl = (u32)x; return; }
                case 6: SET_T(r[n] > r[m]); return;
                case 7: SET_T((int32_t)r[n] > (int32_t)r[m]); return;
                case 8: r[n] -= r[m]; return;
                case 10: { uint64_t x = (uint64_t)r[n] - r[m] - T; r[n] = (u32)x; SET_T(x >> 63); return; }
                case 12: r[n] += r[m]; return;
                case 13: { int64_t x = (int64_t)(int32_t)r[n] * (int32_t)r[m]; mach = (u32)((uint64_t)x >> 32), macl = (u32)x; return; }
                case 14: { uint64_t x = (uint64_t)r[n] + r[m] + T; r[n] = (u32)x; SET_T(x >> 32); return; }
            }
            break;
        case 0x4: {
            u32 *special = m == 0 ? &mach : m == 1 ? &macl : &pr, *control = m == 0 ? &sr : m == 1 ? &gbr : &vbr;
            switch (low) {
                case 0x00: case 0x20: SET_T(r[n] >> 31); r[n] <<= 1; return;
                case 0x01: SET_T(r[n] & 1); r[n] >>= 1; return;
                case 0x21: SET_T(r[n] & 1); r[n] = (u32)((int32_t)r[n] >> 1); return;
                case 0x04: SET_T(r[n] >> 31); r[n] = r[n] << 1 | r[n] >> 31; return;
                case 0x05: SET_T(r[n] & 1); r[n] = r[n] >> 1 | r[n] << 31; return;
                case 0x24: value = r[n] >> 31; r[n] = r[n] << 1 | T; SET_T(value); return;
                case 0x25: value = r[n] & 1; r[n] = r[n] >> 1 | (u32)T << 31; SET_T(value); return;
                case 0x08: r[n] <<= 2; return;
                case 0x18: r[n] <<= 8; return;
                case 0x28: r[n] <<= 16; return;
                case 0x09: r[n] >>= 2; return;
                case 0x19: r[n] >>= 8; return;
                case 0x29: r[n] >>= 16; return;
                case 0x10: SET_T(--r[n] == 0); return;
                case 0x11: SET_T((int32_t)r[n] >= 0); return;
                case 0x15: SET_T((int32_t)r[n] > 0); return;
                case 0x02: case 0x12: case 0x22: r[n] -= 4; store(r[n], 4, *special); return;
                case 0x03: case 0x13: case 0x23: r[n] -= 4; store(r[n], 4, *control); return;
                case 0x06: case 0x16: case 0x26: *special = load(r[n], 4); r[n] += 4; return;
                case 0x07: case 0x17: case 0x27: *control = load(r[n], 4); r[n] += 4; return;
                case 0x0A: case 0x1A: case 0x2A: *special = r[n]; return;
                case 0x0E: case 0x1E: case 0x2E: *control = m ? r[n] : r[n] & 0x3F3; return;
                case 0x0B: case 0x2B:
                    value = r[n];
                    if (!m) pr = at + 4;
                    pc = at;
                    jump(value, true);
                    return;
            }
            break;
        }
        case 0x5: r[n] = load(r[m] + 4 * (u32)d, 4); return;
        case 0x6:
            switch (d) {
                case 0: case 4: value = (u32)(int8_t)load(r[m], 1); if (d == 4) r[m] += 1; r[n] = value; return;
                case 1: case 5: value = (u32)(int16_t)load(r[m], 2); if (d == 5) r[m] += 2; r[n] = value; return;
                case 2: case 6: value = load(r[m], 4); if (d == 6) r[m] += 4; r[n] = value; return;
                case 3: r[n] = r[m]; return;
                case 7: r[n] = ~r[m]; return;
                case 8: r[n] = (r[m] & 0xFFFF0000) | (r[m] & 0xFF) << 8 | (r[m] >> 8 & 0xFF); return;
                case 9: r[n] = r[m] << 16 | r[m] >> 16; return;
                case 10: { uint64_t x = 0 - (uint64_t)r[m] - T; r[n] = (u32)x; SET_T(x >> 63); return; }
                case 11: r[n] = 0 - r[m]; return;
                case 12: r[n] = r[m] & 0xFF; return;
                case 13: r[n] = r[m] & 0xFFFF; return;
                case 14: r[n] = (u32)(int8_t)r[m]; return;
                case 15: r[n] = (u32)(int16_t)r[m]; return;
            }
            break;
        case 0x7: r[n] += (u32)near; return;
        case 0x8:
            switch (n) {
                case 0: store(r[m] + (u32)d, 1, r[0]); return;
                case 1: store(r[m] + 2 * (u32)d, 2, r[0]); return;
                case 4: r[0] = (u32)(int8_t)load(r[m] + (u32)d, 1); return;
                case 5: r[0] = (u32)(int16_t)load(r[m] + 2 * (u32)d, 2); return;
                case 8: SET_T(r[0] == (u32)near); return;
                case 9: if (T) pc = at + 4 + (u32)(near * 2); return;
                case 11: if (!T) pc = at + 4 + (u32)(near * 2); return;
                case 13: case 15:
                    if (T == (n == 13)) {
                        pc = at;
                        jump(at + 4 + (u32)(near * 2), true);
                    }
                    return;
            }
            break;
        case 0x9: r[n] = (u32)(int16_t)load(at + 4 + low * 2, 2); return;
        case 0xA: case 0xB:
            if (op >> 12 == 0xB) pr = at + 4;
            pc = at;
            jump(at + 4 + (u32)((int32_t)(op << 20) >> 19), true);
            return;
        case 0xC:
            switch (n) {
                case 7: r[0] = (at & ~3u) + 4 + low * 4; return;
                case 8: SET_T(!(r[0] & low)); return;
                case 9: r[0] &= low; return;
                case 10: r[0] ^= low; return;
                case 11: r[0] |= low; return;
            }
            break;
        case 0xD: r[n] = load((at & ~3u) + 4 + low * 4, 4); return;
        case 0xE: r[n] = (u32)near; return;
    }
    pc = at;
    stop("Instruction %04x", op);
}

// What an interrupt has to leave as it was
typedef struct {
    int number;
    u32 pc, r[16], others[5];
} Interrupted;

static Interrupted interrupted[14];
static int interrupted_count;

static Interrupted registers(int number) {
    Interrupted now = {number, pc, {0}, {sr & 0x3F3, pr, gbr, mach, macl}};
    memcpy(now.r, r, sizeof(r));
    return now;
}

static void interrupt_ends(void) {
    if (!interrupted_count) stop("rte without an interrupt");
    Interrupted *before = &interrupted[--interrupted_count], now = registers(before->number);
    for (int i = 0; i < 16; i++) {
        if (now.r[i] != before->r[i]) stop("Interrupt %d changed r%d", before->number, i);
    }
    if (now.pc != before->pc || memcmp(now.others, before->others, sizeof(now.others))) stop("Interrupt %d changed a register", before->number);
    if (scu[0xA4 / 4] >> before->number & 1) stop("Interrupt %d was not cleared in IST", before->number);
}

// The most important one that waits and is not masked
static void interrupts(void) {
    static const u8 levels[14] = {15, 14, 13, 12, 11, 10, 9, 8, 8, 6, 6, 5, 3, 2};
    for (int number = 0; number < 14 && waiting; number++) {
        if (!(waiting >> number & 1) || scu[0xA0 / 4] >> number & 1 || (sr >> 4 & 15) >= levels[number]) continue;
        waiting &= ~(1u << number);
        interrupted[interrupted_count++] = registers(number);
        store(r[15] - 4, 4, sr);
        store(r[15] - 8, 4, pc);
        r[15] -= 8;
        pc = load(vbr + 4 * (0x40 + (u32)number), 4);
        sr = (sr & ~0xF0u) | (u32)levels[number] << 4;
        return;
    }
}

// The second CPU runs in turn with the first one, each with its own registers
static void swap_cpus(void) {
    static u32 others[24];
    u32 *mine[] = {&pc, &pr, &sr, &gbr, &vbr, &mach, &macl};
    for (int i = 0; i < 16 + 7; i++) {
        u32 *one = i < 16 ? &r[i] : mine[i - 16], value = *one;
        *one = others[i];
        others[i] = value;
    }
    is_slave = !is_slave;
}

// Loads what the boot ROM would, and from where emulators without one do. A real
// boot ROM also compares the security code, and runs it.
static void start_disc(FILE *file) {
    disc = calloc(330000, 2048);
    data_sectors = (u32)fread(disc, 2048, 330000, file);
    audio_sectors = 0;
    if (data_sectors < 300) stop("A track has at least 300 sectors");
    u8 *boot = disc[0], *volume = disc[16];
    if (memcmp(boot, "SEGA SEGASATURN ", 16)) stop("Not a Saturn disc");
    u32 boot_size = get(boot + 0xE0, 4), to = get(boot + 0xF0, 4);
    if (boot_size < 0x1000 || boot_size > 0x8000) stop("Start of %u bytes", boot_size);
    memcpy(high_ram + 0x2000, boot, boot_size);
    if (memcmp(volume, "\1CD001\1", 8) || get(volume + 84, 4) != data_sectors) stop("No ISO 9660 file system of the disc's size");
    // Both tables of folders, little- and big-endian, lead to folders that start with themselves
    for (int is_big = 0; is_big < 2; is_big++) {
        const u8 *table = disc[is_big ? get(volume + 148, 4) : (u32)volume[140] | (u32)volume[141] << 8];
        for (u32 i = 0; i < get(volume + 136, 4); i += 8 + ((table[i] + 1u) & ~1u)) {
            u32 sector = is_big ? get(table + i + 2, 4) : (u32)table[i + 2] | (u32)table[i + 3] << 8;
            if (!table[i] || sector >= data_sectors || get(disc[sector] + 6, 4) != sector) stop("Wrong table of folders");
        }
    }
    // The first file is after the folder itself and the one it is in
    u8 *entry = disc[get(volume + 156 + 6, 4)];
    entry += entry[0];
    entry += entry[0];
    u32 sector = get(entry + 6, 4), size = get(entry + 14, 4);
    if (!entry[0] || entry[25] & 2 || sector + size / 2048 >= data_sectors) stop("No program on the disc");
    if (to < 0x06004000 || to + size > 0x06100000) stop("%u bytes to %08x", size, to);
    printf("machine: starts %.*s, %u bytes\n", entry[32], entry + 33, size);
    memcpy(high_ram + (to & 0xFFFFF), disc[sector], size);
    pc = 0x06002E00;
    r[15] = get(boot + 0xE4, 4);
    sr = 0;
    draws_pictures = true;
}

int main(int count, char **args) {
    bool is_disc = count == 5 && strcmp(args[1], "-d") == 0;
    bool is_other = count == 3 && strcmp(args[1], "-r2d") == 0;
    u32 end = count == 3 && !is_other ? (u32)strtoul(args[1], NULL, 16) : 0;
    FILE *file = count > 1 ? fopen(args[is_disc ? 2 : count - 1], "rb") : NULL;
    if (!file || (count > 3 && !is_disc)) {
        fprintf(stderr, "Usage: machine [-r2d | end of the code] <program.bin>\n       machine -d <image.iso> <frames> <picture.ppm>\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    memset(high_ram, 0xA5, sizeof(high_ram));       // as nothing clears it
    memset(low_ram, 0xA5, sizeof(low_ram));
    u8 *to = high_ram + 0x4000;
    size_t room = sizeof(high_ram) - 0x4000;
    pc = LOAD_ADDRESS;
    if (is_other) {
        other_ram = calloc(1, 0x1000000);
        to = other_ram + 0x800000;
        room = 0x800000;
        pc = 0xAC800000;
    }
    text_end = end ? end : LOAD_ADDRESS;
    r[15] = is_other ? 0xACFFFFF0 : 0x06002000;
    if (is_disc) {
        start_disc(file);
    } else {
        if (!fread(to, 1, room, file)) stop("%s is empty", args[count - 1]);
        make_disc();
    }
    fclose(file);

    uint64_t last_step = is_disc ? strtoull(args[3], NULL, 10) * FRAME : 0;
    bool started = false;
    for (steps = 1; steps < (is_other ? 2000000000u : 400000000u); steps++) {
        step(false);
        if (is_other) continue;
        cd_run();
        if (smpc_done && steps >= smpc_done) {
            smpc_done = 0;
            smpc[0x63] = 0;
        }
        if (steps % FRAME == VBLANK) raise_interrupt(0);
        if (steps % FRAME == 0) {
            raise_interrupt(1);
            if (vdp1[2] == 2) draw_list();
            if (steps == last_step) {
                save_picture(args[4]);
                printf("machine: frame %s\n", args[3]);
                return 0;
            }
        }
        interrupts();
        if (slave_runs) {
            swap_cpus();
            if (!started) {
                started = true;
                sr = 0xF0;
                vbr = 0x06000400;
                pc = get(high_ram + 0x250, 4);
                r[15] = get(high_ram + 0x2AC, 4);
            }
            step(false);
            swap_cpus();
        }
    }
    stop("The program does not end");
    return 3;
}
