// ============================================================================
// include/saturn_scsp.h - Saturn Custom Sound Processor
// ============================================================================
#ifndef SATURN_SCSP_H
#define SATURN_SCSP_H

#include "saturn.h"

// ============================================================================
// SCSP Register Addresses
// ============================================================================

#define SCSP_RAM        0x25A00000
#define SCSP_RAM_SIZE   0x80000     // 512KB

// Common control registers
#define SCSP_REG(offset) (*(volatile uint16_t*)(SCSP_BASE + (offset)))
#define SCSP_MVOL       SCSP_REG(0x400)     // memory size (0x0200) and master volume (0 to 15)
#define SCSP_RBL        SCSP_REG(0x402)     // ring buffer of the DSP
#define SCSP_MSLC       SCSP_REG(0x408)
#define SCSP_DMEAL      SCSP_REG(0x412)
#define SCSP_DRGA       SCSP_REG(0x414)
#define SCSP_DTLG       SCSP_REG(0x416)

// DSP: coefficients, addresses and program (128 steps of 4 words)
#define SCSP_COEF(n)    SCSP_REG(0x700 + (n) * 2)
#define SCSP_MADRS(n)   SCSP_REG(0x780 + (n) * 2)
#define SCSP_MPRO(n)    SCSP_REG(0x800 + (n) * 2)

// Slot registers (32 slots), of 16 bits
#define SCSP_SLOT_REG(n, offset) SCSP_REG((n) * 0x20 + (offset))
#define SCSP_SLOT_KEY       0x00    // key on, loop, 8 bits, and the top of the start address
#define SCSP_SLOT_SA        0x02    // start address
#define SCSP_SLOT_LSA       0x04    // loop start, in samples
#define SCSP_SLOT_LEA       0x06    // loop end, in samples
#define SCSP_SLOT_ATTACK    0x08    // D2R << 11, D1R << 6, AR
#define SCSP_SLOT_RELEASE   0x0A    // KRS << 10, DL << 5, RR
#define SCSP_SLOT_TL        0x0C    // attenuation
#define SCSP_SLOT_MOD       0x0E    // modulation by other slots
#define SCSP_SLOT_PITCH     0x10    // OCT << 11, FNS
#define SCSP_SLOT_LFO       0x12
#define SCSP_SLOT_INPUT     0x14    // level sent to the DSP
#define SCSP_SLOT_OUTPUT    0x16    // DISDL << 13, DIPAN << 8, EFSDL << 5, EFPAN

// Bits of SCSP_SLOT_KEY
#define SCSP_KEY_EXECUTE    0x1000  // makes the key bits of all slots count
#define SCSP_KEY_ON         0x0800
#define SCSP_KEY_LOOP       0x0020
#define SCSP_KEY_8BIT       0x0010

// ============================================================================
// SCSP Slot Structure
// ============================================================================

typedef struct {
    uint32_t start_addr;      // Sample start address in the sound RAM (even for 16-bit samples)
    uint32_t loop_start;      // Where a loop starts again, in samples from the start (up to 65535)
    uint32_t loop_end;        // Where it ends, in samples from the start (up to 65535)
    uint16_t pitch;           // Pitch (FNS, 0-1023)
    uint8_t octave;           // Octave (-8 to 7, in 4 bits)
    uint8_t total_level;      // Volume (0-255)
    uint8_t pan;              // Pan (0-31), from scsp_calc_pan
    uint8_t attack_rate;      // Attack rate (0-31: 31 is at once, 0 never sounds)
    uint8_t decay_rate;       // Decay rate (0-31)
    uint8_t sustain_rate;     // Decay rate after the sustain level (0-31)
    uint8_t release_rate;     // Release rate (0-31)
    uint8_t sustain_level;    // Sustain level (0-31, 0 is the loudest)
    bool loop_enable;         // Loop on/off
    bool key_on;              // Key on/off
    bool is_8bit;             // Signed samples of 8 bits instead of 16
} ScspSlot;

// ============================================================================
// Function Prototypes
// ============================================================================

// Initialize SCSP: silence, and the sound CPU is off so that this CPU controls the slots
void scsp_init(void);

// Sound RAM access
void scsp_load_sample(uint32_t addr, const void *data, uint32_t size);
void* scsp_get_ram_ptr(uint32_t offset);

// Slot control
void scsp_set_slot(int slot_num, const ScspSlot *slot);
void scsp_key_on(int slot_num);
void scsp_key_off(int slot_num);
void scsp_set_volume(int slot_num, uint8_t volume);
void scsp_set_pan(int slot_num, uint8_t pan);
void scsp_set_pitch(int slot_num, uint16_t pitch, uint8_t octave);

// Plays 16-bit samples at 44100 Hz. The addresses are in the sound RAM; it loops
// from loop_addr, or plays once if that is end_addr.
void scsp_play_sound(int slot, uint32_t addr, uint32_t loop_addr,
                     uint32_t end_addr, uint8_t volume, uint8_t pan);
void scsp_stop_sound(int slot);

// Master controls
void scsp_set_master_volume(uint8_t volume);
void scsp_mute(bool mute);

// DSP functions (if needed): scsp_dsp_run starts a program of up to 512 words
void scsp_dsp_init(void);
void scsp_dsp_run(const uint16_t *program, int length);

// Utility functions
// The octave << 11 | pitch that plays samples at this rate (up to 5 million a second)
uint16_t scsp_calc_pitch(uint32_t sample_rate);
uint8_t scsp_calc_pan(int pan_value);  // -15 (left) to +15 (right)

#endif // SATURN_SCSP_H
