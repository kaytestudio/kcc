// Uses all parts of the Saturn SDK, on the machine of machine.c
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "saturn.h"
#include "saturn_cd.h"
#include "saturn_scsp.h"
#include "saturn_scu.h"
#include "saturn_smpc.h"
#include "saturn_vdp1.h"
#include "saturn_vdp2.h"

extern char _heap_start[], _heap_end[];

static void put(char c) { *(volatile char *)0x2FFF0000 = c; }

static void print(const char *format, ...) {
    va_list args;
    va_start(args, format);
    for (; *format; format++) {
        if (*format != '%') {
            put(*format);
            continue;
        }
        format++;
        if (*format == 's') {
            for (const char *text = va_arg(args, const char *); *text; text++) put(*text);
            continue;
        }
        char digits[12];
        int count = 0, value = va_arg(args, int);
        unsigned rest = value, base = *format == 'x' ? 16 : 10;
        if (*format == 'd' && value < 0) {
            put('-');
            rest = -rest;
        }
        do digits[count++] = "0123456789abcdef"[rest % base]; while (rest /= base);
        while (count) put(digits[--count]);
    }
    va_end(args);
}

static void check(bool ok, const char *what) { print("%s: %s\n", ok ? "ok" : "WRONG", what); }

static int zero[1000];
static int initialized = 1234;
static bool constructed;
static void constructor(void) { constructed = initialized == 1234 && saturn_is_initialized(); }
void (*start_entry)(void) __attribute__((section(".ctors"))) = constructor;

static volatile int vblanks, dmas, slave_count;
static void on_vblank(void) { vblanks++; }
static void on_dma(void) { dmas++; }
static void slave(void) { for (;;) slave_count++; }

static void test_start(void) {
    int sum = 0;
    for (int i = 0; i < 1000; i++) sum |= zero[i];
    check(!sum, "bss is zero");
    check(constructed, "constructors");
    check(_heap_end - _heap_start == 0x100000, "heap");
    check(saturn_is_ntsc() && !saturn_is_pal(), "NTSC");
}

static void test_strings(void) {
    char text[40], other[40];
    memset(text, 'x', sizeof(text));
    strncpy(text, "abc", 6);
    check(!memcmp(text, "abc\0\0\0xx", 8), "strncpy");
    check(strcmp("abc", "abd") < 0 && strcmp("abc", "ab") > 0 && !strcmp("\xff", "\xff") && strcmp("\xff", "a") > 0, "strcmp");
    check(!strncmp("abcd", "abce", 3) && strncmp("abcd", "abce", 4) < 0 && strlen(strcpy(text, "12345")) == 5, "strncmp, strcpy");
    bool ok = true;
    // All ways the addresses can lie, with sizes on both sides of a few words
    for (int to = 0; to < 4; to++) for (int from = 0; from < 4; from++) for (int size = 0; size < 13; size++) {
        for (int i = 0; i < 40; i++) text[i] = i, other[i] = 60 + i;
        memcpy(other + to, text + from, size);
        for (int i = 0; i < 40; i++) ok &= other[i] == (i >= to && i < to + size ? i - to + from : 60 + i);
        memmove(text + to, text + from, size);
        for (int i = 0; i < 40; i++) ok &= text[i] == (i >= to && i < to + size ? i - to + from : i);
        memset(other + to, 0x181, size);
        for (int i = 0; i < 40; i++) ok &= other[i] == (i >= to && i < to + size ? -127 : 60 + i);
    }
    check(ok, "memcpy, memmove, memset");
}

// Interrupts come while this calculates; none may change its registers
static uint32_t calculate(int rounds) {
    uint32_t a = 1, b = 7;
    uint64_t c = 3;
    for (int i = 0; i < rounds; i++) {
        a = a * 1103515245 + 12345;
        b = (b << 5 | b >> 27) ^ a;
        c = c * a + b;
    }
    return a ^ b ^ (uint32_t)(c >> 32) ^ (uint32_t)c;
}

static void test_interrupts(void) {
    uint32_t result = calculate(20000);
    saturn_set_interrupt(SATURN_INT_VBLANK_IN, on_vblank);
    uint32_t frames = saturn_get_frame_count(), ticks = saturn_get_ticks();
    check(calculate(20000) == result, "registers in interrupts");
    saturn_delay_ms(100);
    check(saturn_get_frame_count() - frames >= 6 && saturn_get_ticks() - ticks >= 6, "frames");
    check(vblanks >= 6, "handler");
    saturn_wait_vblank_out();
    saturn_wait_vblank_in();
    check(VDP2_TVSTAT & VDP2_STAT_VBLANK, "wait for VBlank");
    saturn_wait_vblank_out();
    check(!(VDP2_TVSTAT & VDP2_STAT_VBLANK), "wait for its end");

    saturn_disable_interrupts();
    frames = saturn_get_frame_count();
    calculate(20000);
    check(saturn_get_frame_count() == frames, "interrupts off");
    saturn_enable_interrupts();
    saturn_set_interrupt(SATURN_INT_VBLANK_IN, NULL);
    vblanks = 0;
    saturn_delay_ms(40);
    check(!vblanks && saturn_get_frame_count() > frames, "handler removed");
}

static void test_slave(void) {
    check(!saturn_is_slave_enabled(), "second CPU off");
    saturn_init_slave(slave);
    int before = slave_count;
    calculate(1000);
    check(saturn_is_slave_enabled() && slave_count > before, "second CPU");
    smpc_slave_off();
    smpc_wait_ready();
}

static void test_smpc(void) {
    uint16_t pad = smpc_read_pad();
    check(pad == (SMPC_PAD_RIGHT | SMPC_PAD_A), "pad");
    SmpcDateTime time;
    smpc_get_time(&time);
    print("time %d-%d-%d (%d) %d:%d:%d\n", time.year, time.month, time.day, time.day_of_week, time.hour, time.minute, time.second);
    time.year = 2026;
    time.month = 12;
    time.day = 31;
    smpc_set_time(&time);
    smpc_reset_disable();
    smpc_reset_enable();
    smpc_wait_ready();
}

static uint32_t words[3000];
static struct { uint32_t size, to, from; } table[2];

static void test_dma(void) {
    uint32_t *copy = (uint32_t *)(VDP1_VRAM + 0x10000);
    for (int i = 0; i < 3000; i++) words[i] = i * 0x01000193;
    check(scu_dma_transfer(SCU_DMA_CH0, words, copy, sizeof(words), SCU_DMA_MODE_DIRECT), "DMA");
    scu_dma_wait(SCU_DMA_CH0);
    check(!memcmp(copy, words, sizeof(words)), "DMA to VDP1");
    memset(words, 0, sizeof(words));
    saturn_set_interrupt(SATURN_INT_DMA1_END, on_dma);
    check(scu_dma_transfer(SCU_DMA_CH1, copy, words, sizeof(words), SCU_DMA_MODE_DIRECT), "DMA in parts");
    scu_dma_wait(SCU_DMA_CH1);
    check(!memcmp(copy, words, sizeof(words)), "DMA to work RAM");
    check(!scu_dma_transfer(SCU_DMA_CH0, _heap_start, copy, 64, SCU_DMA_MODE_DIRECT), "no DMA from low work RAM");
    check(!scu_dma_transfer(SCU_DMA_CH0, copy, _heap_start, 64, SCU_DMA_MODE_DIRECT), "no DMA to low work RAM");
    table[0].size = 8;
    table[0].to = VDP2_VRAM + 0x100;
    table[0].from = (uint32_t)&words[10];
    table[1].size = 4;
    table[1].to = VDP2_VRAM + 0x200;
    table[1].from = (uint32_t)&words[20] | 0x80000000;
    check(scu_dma_transfer(SCU_DMA_CH2, NULL, table, 0, SCU_DMA_MODE_INDIRECT), "DMA with a table");
    scu_dma_wait(SCU_DMA_CH2);
    check(((uint32_t *)(VDP2_VRAM + 0x100))[1] == words[11] && *(uint32_t *)(VDP2_VRAM + 0x200) == words[20], "table");
    saturn_set_interrupt(SATURN_INT_DMA1_END, NULL);
    check(dmas == 3, "an interrupt for each part");
    uint32_t frames = saturn_get_frame_count();
    calculate(10000);
    check(saturn_get_frame_count() > frames, "other interrupts still on");
}

static void test_video(void) {
    check(*(uint16_t *)VDP1_VRAM & 0x8000, "VDP1 list ends");
    VDP1Command *command = vdp1_get_command(0);
    memset(command, 0, 2 * sizeof(*command));
    command[2].ctrl = VDP1_CTRL_END;
    vdp1_start();
    vdp1_wait_draw_end();
    vdp2_enable_bg(1);
    vdp2_enable_bg(2);
    vdp2_disable_bg(1);
    vdp2_set_scroll(0, 0x12345678, -0x10000);
    for (int i = 1; i < 4; i++) vdp2_set_scroll(i, i << 16, 0);
}

static void test_sound(void) {
    static const uint8_t sample[5] = {1, 2, 3, 4, 5};
    scsp_load_sample(0x1000, sample, 5);
    check(!memcmp(scsp_get_ram_ptr(0x1000), sample, 5), "sample");
    print("pitch %x %x %x %x %x\n", scsp_calc_pitch(44100), scsp_calc_pitch(22050), scsp_calc_pitch(48000), scsp_calc_pitch(8000), scsp_calc_pitch(88200));
    print("pan %x %x %x %x\n", scsp_calc_pan(-15), scsp_calc_pan(0), scsp_calc_pan(15), scsp_calc_pan(100));
    scsp_play_sound(3, 0x11000, 0x11000, 0x11800, 200, 0);
    print("slot");
    for (int i = 0; i < 0x18; i += 2) print(" %x", SCSP_SLOT_REG(3, i));
    scsp_stop_sound(3);
    print("\nkey %x\n", SCSP_SLOT_REG(3, 0));
    scsp_set_pan(16, 5);
    cd_set_volume(128);
    print("CD audio %x %x\n", SCSP_SLOT_REG(16, SCSP_SLOT_OUTPUT), SCSP_SLOT_REG(17, SCSP_SLOT_OUTPUT));
    scsp_set_master_volume(100);
    scsp_mute(true);
    scsp_mute(false);
    print("volume %x\n", SCSP_MVOL);
}

static uint8_t buffer[8 * 2048 + 4];
static int calls;
static bool result;
static void on_read(bool success) { calls++; result = success; }
static void on_file(const CDFileInfo *info) { print("  %s, %d bytes, flags %d\n", info->name, info->size, info->flags); }

static bool is_file(const uint8_t *data, uint32_t from, uint32_t size) {
    for (uint32_t i = from; i < from + size; i++) {
        if (*data++ != ((i * 7 + (i >> 8)) & 0xFF)) return false;
    }
    return true;
}

static void test_cd(void) {
    CDFileInfo info;
    CDTrackInfo track;
    CDSubcodeQ q;
    uint32_t size = 0;
    char title[33];
    check(!cd_get_file_info("HELLO.TXT", &info) && cd_get_last_error() == CD_ERR_NO_INIT, "not without cd_init");
    check(cd_init(), "cd_init");
    cd_get_disc_info(title, &size);
    print("disc '%s', %d seconds, type %d, %d tracks\n", title, size, cd_get_disc_type(), cd_get_num_tracks());
    for (int i = 1; i <= 3; i++) {
        cd_get_track_info(i, &track);
        print("track %d: %d to %d, %s\n", i, track.fad_start, track.fad_end, track.is_audio ? "audio" : "data");
    }
    check(!cd_get_track_info(4, &track) && !cd_get_track_info(0, &track), "no track 4");
    check(cd_is_audio_track(2) && cd_is_data_track(1), "kinds of tracks");

    print("files: %d\n", cd_list_files(on_file));
    check(cd_read_file("hello.txt", buffer, &size), "read a file");
    buffer[size] = 0;
    print("%d bytes: %s", size, buffer);
    memset(buffer, 0x55, sizeof(buffer));
    check(cd_read_file("/LAST.BIN", buffer, &size) && size == 5000 && is_file(buffer, 0, 5000), "file of 5000 bytes");
    check(buffer[5000] == 0x55, "nothing after its end");
    check(!cd_read_file("NONE", buffer, &size), "no such file");
    print("%s\n", cd_get_error_string(cd_get_last_error()));
    check(!cd_change_directory("HELLO.TXT") && cd_change_directory("DATA"), "directory");
    check(cd_get_file_info("LARGE.BIN", &info) && cd_get_file_info("../data/large.bin", &info), "path");
    check(cd_read_sector(info.fad + 3, buffer, 8) && is_file(buffer, 3 * 2048, 8 * 2048), "sectors");
    memset(buffer, 0, sizeof(buffer));
    check(cd_read_sector_dma(info.fad + 9, buffer, 8) && is_file(buffer, 9 * 2048, 8 * 2048), "sectors with DMA");
    // More than the CD block can hold: the drive has to wait for the program
    check(cd_read_sector_dma(info.fad, _heap_start, 300) && is_file((uint8_t *)_heap_start, 0, 300 * 2048), "300 sectors to low work RAM");
    memset(buffer, 0, sizeof(buffer));
    check(cd_read_sector_async(info.fad + 1, buffer, 5, on_read) && !calls, "read in the background");
    check(!cd_read_sector(info.fad, buffer, 1), "one at a time");
    int updates = 0;
    while (cd_update()) updates++;
    check(updates > 2 && calls == 1 && result && is_file(buffer, 2048, 5 * 2048), "its end");
    check(!cd_read_sector(info.fad, buffer + 1, 1), "aligned buffers only");
    cd_set_sector_size(1);
    check(cd_read_sector(info.fad, buffer, 2) && is_file(buffer + 16, 0, 2048) && is_file(buffer + 2352 + 16, 2048, 2048), "sectors of 2352 bytes");
    cd_set_sector_size(0);
    check(cd_change_directory("/") && cd_get_file_info("HELLO.TXT", &info), "back to the root");

    check(cd_play_track(2) && cd_is_playing(), "audio");
    calculate(5000);
    check(cd_get_subcode_q(&q), "subcode");
    print("track %d, control %x\n", q.track_number, q.control_adr);
    cd_pause();
    uint32_t fad = cd_get_current_fad();
    uint8_t minute, second, frame;
    cd_fad_to_msf(fad, &minute, &second, &frame);
    check(!cd_is_playing() && fad > 550 && cd_msf_to_fad(minute, second, frame) == fad, "pause");
    cd_resume();
    check(cd_is_playing() && cd_get_current_fad() - fad < 10, "resume");
    cd_stop();
    check(cd_get_status() == CD_STATUS_STANDBY, "stop");
    check(cd_wait_ready(1000), "ready");
    cd_eject();
    check(!cd_is_disc_present() && !cd_init() && cd_get_last_error() == CD_ERR_NO_DISC, "no disc");
}

int main(int argc, char **argv) {
    test_start();
    test_strings();
    test_interrupts();
    test_slave();
    test_smpc();
    test_dma();
    test_video();
    test_sound();
    test_cd();
    *(volatile uint32_t *)0x2FFF0004 = argc + (argv != NULL);
    return 0;
}
