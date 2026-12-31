// ============================================================================
// saturn_sdk/src/scu.c - SCU Implementation
// ============================================================================
#include "saturn_scu.h"

#define ALL_INTERRUPTS  0xBFFF
#define DMA_START       0x101       // enable, and start now
#define DMA_NOW         7           // started by DMA_START and not by an interrupt
#define DMA_READ_ADD    0x100       // read addresses go up by 4

// The register can't be read, so this is what was written last
static uint32_t interrupt_mask = ALL_INTERRUPTS;

void scu_init(void) {
    // Disable all DMA channels
    for (int ch = 0; ch < 3; ch++) SCU_DEN(ch) = 0;

    // Mask all interrupts initially, and forget those that are waiting
    scu_interrupt_mask(ALL_INTERRUPTS);
    SCU_IST = 0;
}

static bool in_low_work_ram(uint32_t address) {
    return (address & 0x07F00000) == WORK_RAM_LOW;
}

// The hardware counts in 2 bytes on the bus of the video and sound chips, and
// in 4 in the work RAM
static uint32_t write_add(uint32_t address) {
    return (address & 0x07FFFFFF) >= WORK_RAM_HIGH ? 2 : 1;
}

static bool dma_start(SCUDMAChannel ch, uint32_t read, uint32_t write, uint32_t size, uint32_t add, SCUDMAMode mode) {
    uint32_t most = ch == SCU_DMA_CH0 ? 0x100000 : 0x1000;
    if (mode == SCU_DMA_MODE_DIRECT && !size) return true;
    if (in_low_work_ram(write) || in_low_work_ram(read)) return false;
    for (;;) {
        uint32_t part = size > most ? most : size;
        scu_dma_wait(ch);
        SCU_DEN(ch) = 0;
        SCU_DR(ch) = read & 0x07FFFFFF;
        SCU_DW(ch) = write & 0x07FFFFFF;
        SCU_DC(ch) = part & (most - 1);         // 0 is the most
        SCU_DAD(ch) = add;
        SCU_DMD(ch) = (uint32_t)mode << 24 | DMA_NOW;
        SCU_DEN(ch) = DMA_START;
        if (part == size) return true;
        size -= part;
        write += part;
        if (add & DMA_READ_ADD) read += part;
    }
}

bool scu_dma_transfer(SCUDMAChannel ch, const void *src, void *dst,
                      uint32_t size, SCUDMAMode mode) {
    uint32_t write = (uint32_t)dst;
    if (mode == SCU_DMA_MODE_DIRECT) return dma_start(ch, (uint32_t)src, write, size, DMA_READ_ADD | write_add(write), mode);
    // dst is the table, whose entries all get the step for the first one's target
    uint32_t target = ((const uint32_t *)dst)[1];
    return dma_start(ch, 0, write, 0, DMA_READ_ADD | write_add(target), mode);
}

bool scu_dma_read_port(SCUDMAChannel ch, uint32_t port, void *dst, uint32_t size) {
    return dma_start(ch, port, (uint32_t)dst, size, write_add((uint32_t)dst), SCU_DMA_MODE_DIRECT);
}

void scu_dma_wait(SCUDMAChannel ch) {
    // Two bits for each channel: working, and waiting
    while (SCU_DSTA & (0x30 << (ch * 4))) { }
    saturn_purge_cache();
}

void scu_interrupt_mask(uint32_t mask) {
    interrupt_mask = mask & ALL_INTERRUPTS;
    SCU_IMS = interrupt_mask;
}

void scu_interrupt_enable(uint32_t interrupts) {
    scu_interrupt_mask(interrupt_mask & ~interrupts);
}

void scu_interrupt_disable(uint32_t interrupts) {
    scu_interrupt_mask(interrupt_mask | interrupts);
}
