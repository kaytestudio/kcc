// ============================================================================
// saturn_sdk/src/scsp.c - SCSP Implementation
// ============================================================================
#include "saturn_scsp.h"
#include "saturn_smpc.h"
#include <string.h>

#define SLOTS           32
#define MEMORY_512KB    0x0200
#define CD_LEFT         16      // the slots whose effect output has the CD's audio
#define CD_RIGHT        17

static uint8_t master_volume;
static bool is_muted;

static void write_master_volume(void) {
    SCSP_MVOL = MEMORY_512KB | (is_muted ? 0 : master_volume >> 4);
}

void scsp_init(void) {
    // The sound CPU would run what is in its memory while that is cleared
    smpc_sound_off();
    smpc_wait_ready();

    is_muted = true;
    write_master_volume();
    for (int slot = 0; slot < SLOTS; slot++) {
        for (int reg = 0; reg < 0x18; reg += 2) SCSP_SLOT_REG(slot, reg) = 0;
    }
    SCSP_SLOT_REG(0, SCSP_SLOT_KEY) = SCSP_KEY_EXECUTE;     // all keys are off
    scsp_dsp_init();
    saturn_clear(SCSP_RAM, SCSP_RAM_SIZE);

    // The CD's audio: all of it, left and right
    SCSP_SLOT_REG(CD_LEFT, SCSP_SLOT_OUTPUT) = 7 << 5 | 0x1F;
    SCSP_SLOT_REG(CD_RIGHT, SCSP_SLOT_OUTPUT) = 7 << 5 | 0x0F;
    is_muted = false;
    scsp_set_master_volume(255);
}

void scsp_load_sample(uint32_t addr, const void *data, uint32_t size) {
    // This bus takes 16 bits at once
    volatile uint16_t *to = scsp_get_ram_ptr(addr & ~1u);
    const uint8_t *from = data;
    for (; size >= 2; size -= 2, from += 2) *to++ = from[0] << 8 | from[1];
    if (size) *(volatile uint8_t *)to = *from;
}

void* scsp_get_ram_ptr(uint32_t offset) {
    return (void *)(SCSP_RAM + (offset & (SCSP_RAM_SIZE - 1)));
}

static void set_key(int slot_num, bool on) {
    uint16_t key = SCSP_SLOT_REG(slot_num, SCSP_SLOT_KEY) & ~(SCSP_KEY_EXECUTE | SCSP_KEY_ON);
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_KEY) = key | SCSP_KEY_EXECUTE | (on ? SCSP_KEY_ON : 0);
}

void scsp_set_slot(int slot_num, const ScspSlot *slot) {
    set_key(slot_num, false);
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_SA) = slot->start_addr & 0xFFFF;
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_LSA) = slot->loop_start;
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_LEA) = slot->loop_end;
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_ATTACK) =
        (slot->sustain_rate & 31) << 11 | (slot->decay_rate & 31) << 6 | (slot->attack_rate & 31);
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_RELEASE) =
        0xF << 10 | (slot->sustain_level & 31) << 5 | (slot->release_rate & 31);        // rates that ignore the pitch
    scsp_set_volume(slot_num, slot->total_level);
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_MOD) = 0;
    scsp_set_pitch(slot_num, slot->pitch, slot->octave);
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_LFO) = 0;
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_INPUT) = 0;
    scsp_set_pan(slot_num, slot->pan);
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_KEY) = (slot->loop_enable ? SCSP_KEY_LOOP : 0) |
        (slot->is_8bit ? SCSP_KEY_8BIT : 0) | (slot->start_addr >> 16 & 0xF);
    if (slot->key_on) scsp_key_on(slot_num);
}

void scsp_key_on(int slot_num) { set_key(slot_num, true); }
void scsp_key_off(int slot_num) { set_key(slot_num, false); }

void scsp_set_volume(int slot_num, uint8_t volume) {
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_TL) = 255 - volume;       // the register makes it quieter
}

void scsp_set_pan(int slot_num, uint8_t pan) {
    // Slots 16 and 17 have the CD's audio in the lower half
    uint16_t effect = SCSP_SLOT_REG(slot_num, SCSP_SLOT_OUTPUT) & 0x00FF;
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_OUTPUT) = 7 << 13 | (pan & 31) << 8 | effect;
}

void scsp_set_pitch(int slot_num, uint16_t pitch, uint8_t octave) {
    SCSP_SLOT_REG(slot_num, SCSP_SLOT_PITCH) = (octave & 15) << 11 | (pitch & 0x3FF);
}

void scsp_play_sound(int slot, uint32_t addr, uint32_t loop_addr,
                     uint32_t end_addr, uint8_t volume, uint8_t pan) {
    ScspSlot settings;
    memset(&settings, 0, sizeof(settings));
    settings.start_addr = addr;
    settings.loop_start = (loop_addr - addr) / 2;
    settings.loop_end = (end_addr - addr) / 2;
    settings.total_level = volume;
    settings.pan = pan;
    settings.attack_rate = 31;
    settings.release_rate = 31;
    settings.loop_enable = loop_addr < end_addr;
    settings.key_on = true;
    scsp_set_slot(slot, &settings);
}

void scsp_stop_sound(int slot) {
    scsp_key_off(slot);
}

void scsp_set_master_volume(uint8_t volume) {
    master_volume = volume;
    write_master_volume();
}

void scsp_mute(bool mute) {
    is_muted = mute;
    write_master_volume();
}

void scsp_dsp_init(void) {
    for (int i = 0; i < 512; i++) SCSP_MPRO(i) = 0;
    for (int i = 0; i < 64; i++) SCSP_COEF(i) = 0;
    for (int i = 0; i < 32; i++) SCSP_MADRS(i) = 0;
}

void scsp_dsp_run(const uint16_t *program, int length) {
    for (int i = 0; i < 512; i++) SCSP_MPRO(i) = i < length ? program[i] : 0;
}

uint16_t scsp_calc_pitch(uint32_t sample_rate) {
    // 44100 * 2^octave * (1 + FNS / 1024)
    int octave = 0;
    uint32_t base = 44100u << 8, rate = sample_rate << 8;
    while (rate >= base * 2 && octave < 6) {
        base *= 2;
        octave++;
    }
    while (rate < base && octave > -8) {
        rate *= 2;
        octave--;
    }
    if (rate < base) return 8 << 11;
    uint32_t fns = ((uint64_t)(rate - base) << 10) / base;
    return (octave & 15) << 11 | fns;
}

uint8_t scsp_calc_pan(int pan_value) {
    if (pan_value < -15) pan_value = -15;
    if (pan_value > 15) pan_value = 15;
    // The lower bits make one side quieter: the right one with 0x10
    return pan_value < 0 ? 0x10 | -pan_value : pan_value;
}
