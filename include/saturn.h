// ============================================================================
// include/saturn.h - Sega Saturn Hardware Definitions
// ============================================================================
#ifndef SATURN_H
#define SATURN_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Memory. Work RAM is used through the cache. The addresses from 0x20000000 are
// the same buses without it, as the hardware has to see every write.
#define BOOT_ROM            0x00000000
#define WORK_RAM_LOW        0x00200000      // 1 MB, slower, and the SCU's DMA can't use it
#define WORK_RAM_HIGH       0x06000000      // 1 MB; the first 16 KB belong to the boot ROM
// A color of 16 bits for VDP1 and VDP2, from 0 to 31 each
#define SATURN_RGB(r, g, b) (0x8000 | (b) << 10 | (g) << 5 | (r))

#define UNCACHED(address)   ((address) | 0x20000000)
#define VDP1_VRAM           0x25C00000      // 512 KB
#define VDP1_FB             0x25C80000      // 256 KB
#define VDP2_VRAM           0x25E00000      // 512 KB
#define VDP2_CRAM           0x25F00000      // 4 KB; not for bytes

// Hardware Registers Base Addresses
#define SMPC_BASE           0x20100000
#define CD_BASE             0x25890000
#define SCSP_BASE           0x25B00000
#define VDP1_BASE           0x25D00000
#define VDP2_BASE           0x25F80000
#define SCU_BASE            0x25FE0000

// System Manager & Peripheral Control (SMPC); saturn_smpc.h has the commands
#define SMPC_IREG(n)        (*(volatile uint8_t*)(SMPC_BASE + 0x01 + (n) * 2))     // 0 to 6
#define SMPC_COMREG         (*(volatile uint8_t*)(SMPC_BASE + 0x1F))
#define SMPC_OREG(n)        (*(volatile uint8_t*)(SMPC_BASE + 0x21 + (n) * 2))     // 0 to 31
#define SMPC_SR             (*(volatile uint8_t*)(SMPC_BASE + 0x61))
#define SMPC_SF             (*(volatile uint8_t*)(SMPC_BASE + 0x63))
#define SMPC_DDR1           (*(volatile uint8_t*)(SMPC_BASE + 0x79))
#define SMPC_DDR2           (*(volatile uint8_t*)(SMPC_BASE + 0x7B))
#define SMPC_IOSEL          (*(volatile uint8_t*)(SMPC_BASE + 0x7D))
#define SMPC_EXLE           (*(volatile uint8_t*)(SMPC_BASE + 0x7F))

// System Control Unit (SCU). Each of the three DMA channels has a set of registers.
#define SCU_REG(offset)     (*(volatile uint32_t*)(SCU_BASE + (offset)))
#define SCU_DR(channel)     SCU_REG((channel) * 0x20 + 0x00)    // read address
#define SCU_DW(channel)     SCU_REG((channel) * 0x20 + 0x04)    // write address
#define SCU_DC(channel)     SCU_REG((channel) * 0x20 + 0x08)    // bytes
#define SCU_DAD(channel)    SCU_REG((channel) * 0x20 + 0x0C)    // what is added to the addresses
#define SCU_DEN(channel)    SCU_REG((channel) * 0x20 + 0x10)    // enable and start
#define SCU_DMD(channel)    SCU_REG((channel) * 0x20 + 0x14)    // mode
#define SCU_DSTA            SCU_REG(0x7C)

// Interrupt Control
#define SCU_IMS             SCU_REG(0xA0)   // write-only; a bit that is 1 stops that interrupt
#define SCU_IST             SCU_REG(0xA4)   // writing a 0 clears that bit
#define SCU_AIACK           SCU_REG(0xA8)

// Interrupts of the SCU: their bit in SCU_IMS and SCU_IST
typedef enum {
    SATURN_INT_VBLANK_IN = 0,
    SATURN_INT_VBLANK_OUT = 1,
    SATURN_INT_HBLANK_IN = 2,
    SATURN_INT_TIMER0 = 3,
    SATURN_INT_TIMER1 = 4,
    SATURN_INT_DSP_END = 5,
    SATURN_INT_SOUND = 6,
    SATURN_INT_SMPC = 7,
    SATURN_INT_PAD = 8,
    SATURN_INT_DMA2_END = 9,
    SATURN_INT_DMA1_END = 10,
    SATURN_INT_DMA0_END = 11,
    SATURN_INT_DMA_ILLEGAL = 12,
    SATURN_INT_DRAW_END = 13,
    SATURN_INT_COUNT = 14
} SaturnInterrupt;

// Function Prototypes

/** Sets the hardware up. The startup code (crt0.S) calls this before main. */
void saturn_init(void);
bool saturn_is_initialized(void);

/** Runs a function on the second CPU, which shares the memory. It must not return. */
void saturn_init_slave(void (*entry)(void));
bool saturn_is_slave_enabled(void);

/** Sets the function that an interrupt calls, which must be short; NULL turns the interrupt off. */
void saturn_set_interrupt(SaturnInterrupt interrupt, void (*handler)(void));
void saturn_disable_interrupts(void);
void saturn_enable_interrupts(void);

/** Waits until the screen is not drawn (in), or is drawn again (out). */
void saturn_wait_vblank_in(void);
void saturn_wait_vblank_out(void);
uint32_t saturn_get_ticks(void);            // frames since the start
uint32_t saturn_get_frame_count(void);
void saturn_delay_ms(uint32_t ms);
bool saturn_is_pal(void);
bool saturn_is_ntsc(void);

/** Fills hardware memory with 0, 32 bits at a time; both must be multiples of 4. */
void saturn_clear(uint32_t address, uint32_t bytes);

/** Forgets what the cache has, after something else changed the memory. */
void saturn_purge_cache(void);

#endif // SATURN_H
