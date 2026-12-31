// ============================================================================
// saturn_sdk/src/saturn_init.c - Saturn Hardware Initialization
// ============================================================================
#include "saturn.h"
#include "saturn_smpc.h"
#include "saturn_vdp1.h"
#include "saturn_vdp2.h"
#include "saturn_scu.h"
#include "saturn_scsp.h"

// Registers inside the CPU
#define CPU_CCR     (*(volatile uint8_t*)0xFFFFFE92)    // cache
#define CPU_WTCSR   (*(volatile uint16_t*)0xFFFFFE80)   // watchdog

#define CACHE_ON    0x01
#define CACHE_PURGE 0x10

// The tables of interrupt vectors are at the start of the high work RAM, where
// the boot ROM made them. It also looks there for what the second CPU runs.
#define FIRST_SCU_VECTOR    0x40
#define SLAVE_ENTRY         (*(volatile uint32_t*)0x26000250)
#define SLAVE_STACK         (*(volatile uint32_t*)0x260002AC)

// From crt0.S and the linker script
extern void (*const saturn_vectors[SATURN_INT_COUNT])(void);
extern char slave_stack_top[];

// Global tick counter for timing
static volatile uint32_t g_tick_counter = 0;
static volatile uint32_t g_frame_counter = 0;
static volatile bool g_vblank_flag = false;

// System state
static bool g_system_initialized = false;
static volatile bool g_slave_cpu_enabled = false;
static void (*volatile g_handlers[SATURN_INT_COUNT])(void);

// ============================================================================
// Low-Level Hardware Initialization
// ============================================================================

static void saturn_init_cache(void) {
    CPU_CCR = 0;
    CPU_CCR = CACHE_PURGE;
    CPU_CCR = CACHE_ON;
}

static void saturn_init_watchdog(void) {
    CPU_WTCSR = 0xA500;         // 0xA5 is the key for this register: stop it
}

void saturn_purge_cache(void) {
    CPU_CCR = CACHE_ON | CACHE_PURGE;
}

void saturn_clear(uint32_t address, uint32_t bytes) {
    volatile uint32_t *memory = (volatile uint32_t *)address;
    for (uint32_t i = 0; i < bytes / 4; i++) memory[i] = 0;
}

// ============================================================================
// Interrupts
// ============================================================================

static void vblank_in_handler(void) {
    g_tick_counter++;
    g_frame_counter++;
    g_vblank_flag = true;
}

static void vblank_out_handler(void) {
    g_vblank_flag = false;
}

/** crt0.S calls this for each interrupt of the SCU. */
void saturn_interrupt(int number) {
    SCU_IST = ~(1u << number);
    if (number == SATURN_INT_VBLANK_IN) vblank_in_handler();
    if (number == SATURN_INT_VBLANK_OUT) vblank_out_handler();
    void (*handler)(void) = g_handlers[number];
    if (handler) handler();
}

void saturn_set_interrupt(SaturnInterrupt interrupt, void (*handler)(void)) {
    if (interrupt >= SATURN_INT_COUNT) return;
    g_handlers[interrupt] = handler;
    // The SDK itself needs these two
    if (interrupt == SATURN_INT_VBLANK_IN || interrupt == SATURN_INT_VBLANK_OUT) return;
    if (handler) scu_interrupt_enable(1 << interrupt);
    else scu_interrupt_disable(1 << interrupt);
}

void saturn_disable_interrupts(void) {
    __asm__ volatile("stc sr,r0\n\t"
                     "or #0xF0,r0\n\t"
                     "ldc r0,sr"
                     ::: "r0", "memory");
}

void saturn_enable_interrupts(void) {
    __asm__ volatile("stc sr,r0\n\t"
                     "and #0x0F,r0\n\t"
                     "ldc r0,sr"
                     ::: "r0", "memory");
}

static void sh2_set_vbr(uint32_t addr) {
    __asm__ volatile("ldc %0,vbr" : : "r"(addr));
}

static void saturn_init_interrupts(void) {
    volatile uint32_t *vectors = (volatile uint32_t *)UNCACHED(WORK_RAM_HIGH);
    for (int i = 0; i < SATURN_INT_COUNT; i++) {
        vectors[FIRST_SCU_VECTOR + i] = (uint32_t)saturn_vectors[i];
    }
    sh2_set_vbr(WORK_RAM_HIGH);
    scu_interrupt_enable(1 << SATURN_INT_VBLANK_IN | 1 << SATURN_INT_VBLANK_OUT);
}

// ============================================================================
// Public Initialization Function
// ============================================================================

void saturn_init(void) {
    if (g_system_initialized) {
        return;
    }

    saturn_disable_interrupts();
    saturn_init_watchdog();
    saturn_init_cache();

    scu_init();
    smpc_init();

    vdp1_init();
    vdp2_init();
    scsp_init();

    saturn_init_interrupts();
    saturn_enable_interrupts();
    g_system_initialized = true;
}

void saturn_init_slave(void (*entry)(void)) {
    if (g_slave_cpu_enabled) {
        return;
    }
    // The boot ROM starts it with these
    smpc_slave_off();
    smpc_wait_ready();
    SLAVE_ENTRY = (uint32_t)entry;
    SLAVE_STACK = (uint32_t)slave_stack_top;
    smpc_slave_on();
    smpc_wait_ready();
    g_slave_cpu_enabled = true;
}

void saturn_wait_vblank_in(void) {
    while (!g_vblank_flag) { }
}

void saturn_wait_vblank_out(void) {
    while (g_vblank_flag) { }
}

uint32_t saturn_get_ticks(void) {
    return g_tick_counter;
}

uint32_t saturn_get_frame_count(void) {
    return g_frame_counter;
}

void saturn_delay_ms(uint32_t ms) {
    uint32_t rate = saturn_is_pal() ? 50 : 60;
    uint32_t frames = ms / 1000 * rate + (ms % 1000 * rate + 999) / 1000;
    uint32_t start = g_frame_counter;
    while ((g_frame_counter - start) < frames) { }
}

bool saturn_is_initialized(void) {
    return g_system_initialized;
}

bool saturn_is_pal(void) {
    return (VDP2_TVSTAT & VDP2_STAT_PAL) != 0;
}

bool saturn_is_ntsc(void) {
    return !saturn_is_pal();
}

bool saturn_is_slave_enabled(void) {
    return g_slave_cpu_enabled;
}
