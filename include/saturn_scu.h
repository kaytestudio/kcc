//
// Created by Pedro Dias Vicente on 15/01/2026.
//

// ============================================================================
// include/saturn_scu.h - SCU (System Control Unit) Definitions
// ============================================================================
#ifndef SATURN_SCU_H
#define SATURN_SCU_H

#include "saturn.h"

// DMA Channels
typedef enum {
    SCU_DMA_CH0 = 0,
    SCU_DMA_CH1 = 1,
    SCU_DMA_CH2 = 2
} SCUDMAChannel;

// DMA Transfer Modes
typedef enum {
    SCU_DMA_MODE_DIRECT = 0,
    SCU_DMA_MODE_INDIRECT = 1
} SCUDMAMode;

/** Stops the DMA and all interrupts. */
void scu_init(void);

/**
 * Starts a copy between two buses; scu_dma_wait waits for its end. Channel 0
 * copies up to 1 MB at once, the others 4 KB (a longer copy is made in parts).
 * In indirect mode dst is a table of {size, write address, read address}, whose
 * last read address has its top bit set, and size is not used.
 * Returns false for an address in the low work RAM, which the DMA can't use.
 */
bool scu_dma_transfer(SCUDMAChannel ch, const void *src, void *dst,
                      uint32_t size, SCUDMAMode mode);
/** The same from an address that stays, such as a data port. */
bool scu_dma_read_port(SCUDMAChannel ch, uint32_t port, void *dst, uint32_t size);
void scu_dma_wait(SCUDMAChannel ch);

/** A bit that is 1 (1 << SATURN_INT_...) stops that interrupt. */
void scu_interrupt_mask(uint32_t mask);
void scu_interrupt_enable(uint32_t interrupts);
void scu_interrupt_disable(uint32_t interrupts);

#endif // SATURN_SCU_H
