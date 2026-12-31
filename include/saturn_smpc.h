// ============================================================================
// include/saturn_smpc.h - Saturn System Management & Peripheral Control
// ============================================================================
#ifndef SATURN_SMPC_H
#define SATURN_SMPC_H

#include "saturn.h"

// ============================================================================
// SMPC Commands
// ============================================================================

#define SMPC_CMD_MSHON      0x00  // Master SH2 ON
#define SMPC_CMD_SSHON      0x02  // Slave SH2 ON
#define SMPC_CMD_SSHOFF     0x03  // Slave SH2 OFF
#define SMPC_CMD_SNDON      0x06  // Sound ON
#define SMPC_CMD_SNDOFF     0x07  // Sound OFF
#define SMPC_CMD_CDON       0x08  // CD ON
#define SMPC_CMD_CDOFF      0x09  // CD OFF
#define SMPC_CMD_INTBACK    0x10  // Interrupt back (get peripheral data)
#define SMPC_CMD_SETTIME    0x16  // Set time
#define SMPC_CMD_SETSMEM    0x17  // Set SMEM
#define SMPC_CMD_NMIREQ     0x18  // NMI request
#define SMPC_CMD_RESENAB    0x19  // Reset enable
#define SMPC_CMD_RESDISA    0x1A  // Reset disable

// ============================================================================
// Status Flags
// ============================================================================

#define SMPC_SR_PDL     0x40  // Peripheral data location
#define SMPC_SR_NPE     0x20  // NP data enable
#define SMPC_SR_SF      0x01  // Status flag

// Buttons, as smpc_read_pad gives them
#define SMPC_PAD_RIGHT   0x8000
#define SMPC_PAD_LEFT    0x4000
#define SMPC_PAD_DOWN    0x2000
#define SMPC_PAD_UP      0x1000
#define SMPC_PAD_START   0x0800
#define SMPC_PAD_A       0x0400
#define SMPC_PAD_C       0x0200
#define SMPC_PAD_B       0x0100
#define SMPC_PAD_R       0x0080
#define SMPC_PAD_X       0x0040
#define SMPC_PAD_Y       0x0020
#define SMPC_PAD_Z       0x0010
#define SMPC_PAD_L       0x0008

// ============================================================================
// Function Prototypes
// ============================================================================

// Initialize SMPC
void smpc_init(void);

// Send command to SMPC
void smpc_command(uint8_t cmd);

// Wait for command completion
void smpc_wait_ready(void);

// CPU control
void smpc_master_on(void);
void smpc_slave_on(void);
void smpc_slave_off(void);

// Sound control
void smpc_sound_on(void);
void smpc_sound_off(void);

// CD control
void smpc_cd_on(void);
void smpc_cd_off(void);

// Peripheral input. smpc_intback asks for the data (best after the screen was
// drawn), smpc_get_peripheral_data waits for it and copies the output registers.
void smpc_intback(void);
void smpc_get_peripheral_data(uint8_t *data, int length);

// Both of these for the control pad in the first port: the buttons that are pressed
uint16_t smpc_read_pad(void);

// RTC functions
typedef struct {
    uint16_t year;          // all four digits
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    uint8_t day_of_week;    // 0 is Sunday
} SmpcDateTime;

void smpc_get_time(SmpcDateTime *dt);
void smpc_set_time(const SmpcDateTime *dt);

// System reset
void smpc_reset_enable(void);
void smpc_reset_disable(void);
void smpc_nmi_request(void);

#endif // SATURN_SMPC_H