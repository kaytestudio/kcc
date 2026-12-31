//
// Created by Pedro Dias Vicente on 15/01/2026.
//

// ============================================================================
// include/saturn_vdp2.h - VDP2 (2D Backgrounds) Definitions
// ============================================================================
#ifndef SATURN_VDP2_H
#define SATURN_VDP2_H

#include "saturn.h"

// VDP2 Registers. Only the first six can be read.
#define VDP2_REG(offset) (*(volatile uint16_t*)(VDP2_BASE + (offset)))
#define VDP2_TVMD       VDP2_REG(0x000)
#define VDP2_EXTEN      VDP2_REG(0x002)
#define VDP2_TVSTAT     VDP2_REG(0x004)
#define VDP2_VRSIZE     VDP2_REG(0x006)
#define VDP2_HCNT       VDP2_REG(0x008)
#define VDP2_VCNT       VDP2_REG(0x00A)
#define VDP2_RAMCTL     VDP2_REG(0x00E)
#define VDP2_BGON       VDP2_REG(0x020)
#define VDP2_MZCTL      VDP2_REG(0x022)
#define VDP2_SFSEL      VDP2_REG(0x024)
#define VDP2_SFCODE     VDP2_REG(0x026)
#define VDP2_CHCTLA     VDP2_REG(0x028)
#define VDP2_CHCTLB     VDP2_REG(0x02A)
#define VDP2_BMPNA      VDP2_REG(0x02C)
#define VDP2_BMPNB      VDP2_REG(0x02E)
#define VDP2_PNCN0      VDP2_REG(0x030)
#define VDP2_PNCN1      VDP2_REG(0x032)
#define VDP2_PNCN2      VDP2_REG(0x034)
#define VDP2_PNCN3      VDP2_REG(0x036)
#define VDP2_PNCR       VDP2_REG(0x038)
#define VDP2_PLSZ       VDP2_REG(0x03A)
#define VDP2_MPOFN      VDP2_REG(0x03C)
#define VDP2_MPOFR      VDP2_REG(0x03E)
#define VDP2_CYC(n)     VDP2_REG(0x010 + (n) * 2)   // access patterns of the video memory, 0 to 7
#define VDP2_MPN(n)     VDP2_REG(0x040 + (n) * 2)   // maps: MPABN0, MPCDN0, MPABN1...

#define VDP2_BKTAU      VDP2_REG(0x0AC)     // where the back color is, in 2 bytes
#define VDP2_BKTAL      VDP2_REG(0x0AE)
#define VDP2_SPCTL      VDP2_REG(0x0E0)     // what the pixels of VDP1 mean

// TVSTAT
#define VDP2_STAT_PAL    0x0001
#define VDP2_STAT_ODD    0x0002
#define VDP2_STAT_HBLANK 0x0004
#define VDP2_STAT_VBLANK 0x0008

// Background Control: scroll position and coordinate increment
#define VDP2_SCXIN0     VDP2_REG(0x070)
#define VDP2_SCXDN0     VDP2_REG(0x072)
#define VDP2_SCYIN0     VDP2_REG(0x074)
#define VDP2_SCYDN0     VDP2_REG(0x076)
#define VDP2_ZMXIN0     VDP2_REG(0x078)
#define VDP2_ZMYIN0     VDP2_REG(0x07C)
#define VDP2_SCXIN1     VDP2_REG(0x080)
#define VDP2_SCXDN1     VDP2_REG(0x082)
#define VDP2_SCYIN1     VDP2_REG(0x084)
#define VDP2_SCYDN1     VDP2_REG(0x086)
#define VDP2_ZMXIN1     VDP2_REG(0x088)
#define VDP2_ZMYIN1     VDP2_REG(0x08C)
#define VDP2_SCXN2      VDP2_REG(0x090)
#define VDP2_SCYN2      VDP2_REG(0x092)
#define VDP2_SCXN3      VDP2_REG(0x094)
#define VDP2_SCYN3      VDP2_REG(0x096)

// Priorities, 1 to 7 with the highest in front. What has 0 is not shown.
#define VDP2_PRISA      VDP2_REG(0x0F0)     // sprites, to PRISD at 0x0F6
#define VDP2_PRINA      VDP2_REG(0x0F8)     // NBG0, and NBG1 << 8
#define VDP2_PRINB      VDP2_REG(0x0FA)     // NBG2, and NBG3 << 8
#define VDP2_PRIR       VDP2_REG(0x0FC)     // RBG0

// Display Enable Bits
#define VDP2_DISP_NBG0  (1 << 0)
#define VDP2_DISP_NBG1  (1 << 1)
#define VDP2_DISP_NBG2  (1 << 2)
#define VDP2_DISP_NBG3  (1 << 3)
#define VDP2_DISP_RBG0  (1 << 4)

/** Clears the video and color memory and turns the 320x224 display on, without backgrounds. */
void vdp2_init(void);
void vdp2_enable_bg(uint16_t bg_mask);
void vdp2_disable_bg(uint16_t bg_mask);
/** The color where nothing else is. It takes the last 2 bytes of the video memory. */
void vdp2_set_back_color(uint16_t color);
/** Scrolls NBG0 to NBG3. x and y are 16.16 numbers; NBG2 and NBG3 have no fraction. */
void vdp2_set_scroll(int bg, int x, int y);

#endif // SATURN_VDP2_H
