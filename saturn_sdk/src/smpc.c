// ============================================================================
// saturn_sdk/src/smpc.c - SMPC Implementation
// ============================================================================
#include "saturn_smpc.h"

void smpc_init(void) {
    // The boot ROM's last command may still be running
    smpc_wait_ready();
    // The SMPC reads the control pads, and not the CPU
    SMPC_DDR1 = 0;
    SMPC_DDR2 = 0;
    SMPC_IOSEL = 0;
    SMPC_EXLE = 0;
}

void smpc_wait_ready(void) {
    while (SMPC_SF & SMPC_SR_SF) { }
}

// The parameters in IREG have to be written after smpc_wait_ready
static void start(uint8_t cmd) {
    SMPC_SF = 1;            // the SMPC makes it 0 at the end of the command
    SMPC_COMREG = cmd;
}

void smpc_command(uint8_t cmd) {
    smpc_wait_ready();
    start(cmd);
}

void smpc_master_on(void) { smpc_command(SMPC_CMD_MSHON); }
void smpc_slave_on(void) { smpc_command(SMPC_CMD_SSHON); }
void smpc_slave_off(void) { smpc_command(SMPC_CMD_SSHOFF); }
void smpc_sound_on(void) { smpc_command(SMPC_CMD_SNDON); }
void smpc_sound_off(void) { smpc_command(SMPC_CMD_SNDOFF); }
void smpc_cd_on(void) { smpc_command(SMPC_CMD_CDON); }
void smpc_cd_off(void) { smpc_command(SMPC_CMD_CDOFF); }
void smpc_reset_enable(void) { smpc_command(SMPC_CMD_RESENAB); }
void smpc_reset_disable(void) { smpc_command(SMPC_CMD_RESDISA); }
void smpc_nmi_request(void) { smpc_command(SMPC_CMD_NMIREQ); }

static void ask(uint8_t status, uint8_t pads) {
    smpc_wait_ready();
    SMPC_IREG(0) = status;
    SMPC_IREG(1) = pads;
    SMPC_IREG(2) = 0xF0;
    start(SMPC_CMD_INTBACK);
}

void smpc_intback(void) {
    ask(0, 0x08);           // only the pads, up to 15 bytes of each port
}

void smpc_get_peripheral_data(uint8_t *data, int length) {
    smpc_wait_ready();
    for (int i = 0; i < length; i++) data[i] = i < 32 ? SMPC_OREG(i) : 0;
    if (SMPC_SR & SMPC_SR_NPE) SMPC_IREG(0) = 0x40;     // the rest is not needed
}

uint16_t smpc_read_pad(void) {
    uint8_t data[4];
    smpc_intback();
    smpc_get_peripheral_data(data, 4);
    // One device in the port, whose data starts with two bytes of buttons that are 0 when pressed
    if (data[0] != 0xF1 || (data[1] & 0x0F) < 2) return 0;
    return (uint16_t)~(data[2] << 8 | data[3]) & 0xFFF8;
}

static uint8_t from_bcd(uint8_t value) { return (value >> 4) * 10 + (value & 15); }
static uint8_t to_bcd(uint8_t value) { return value / 10 << 4 | value % 10; }

void smpc_get_time(SmpcDateTime *dt) {
    ask(1, 0);              // only the status, with the time
    smpc_wait_ready();
    dt->year = from_bcd(SMPC_OREG(1)) * 100 + from_bcd(SMPC_OREG(2));
    dt->day_of_week = SMPC_OREG(3) >> 4;
    dt->month = SMPC_OREG(3) & 15;
    dt->day = from_bcd(SMPC_OREG(4));
    dt->hour = from_bcd(SMPC_OREG(5));
    dt->minute = from_bcd(SMPC_OREG(6));
    dt->second = from_bcd(SMPC_OREG(7));
}

void smpc_set_time(const SmpcDateTime *dt) {
    smpc_wait_ready();
    SMPC_IREG(0) = to_bcd(dt->year / 100);
    SMPC_IREG(1) = to_bcd(dt->year % 100);
    SMPC_IREG(2) = dt->day_of_week << 4 | dt->month;
    SMPC_IREG(3) = to_bcd(dt->day);
    SMPC_IREG(4) = to_bcd(dt->hour);
    SMPC_IREG(5) = to_bcd(dt->minute);
    SMPC_IREG(6) = to_bcd(dt->second);
    start(SMPC_CMD_SETTIME);
}
