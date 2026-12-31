// ============================================================================
// saturn_sdk/src/cd_block.c - CD-ROM Block Interface
// ============================================================================
#include "saturn_cd.h"
#include "saturn_scu.h"
#include "saturn_scsp.h"
#include "saturn_vdp2.h"
#include <string.h>

// ============================================================================
// CD Block Hardware Registers
// ============================================================================

#define CD_REG(offset)  (*(volatile uint16_t*)(CD_BASE + (offset)))
#define CD_HIRQ         CD_REG(0x08)    // Host IRQ; writing a 0 clears that bit
#define CD_CR1          CD_REG(0x18)    // Command Register 1
#define CD_CR2          CD_REG(0x1C)    // Command Register 2
#define CD_CR3          CD_REG(0x20)    // Command Register 3
#define CD_CR4          CD_REG(0x24)    // Command Register 4; writing it starts the command
#define CD_INFO_PORT    (*(volatile uint16_t*)0x25898000)   // Table of contents and subcode
#define CD_DATA_PORT    0x25818000                          // Sectors, by 32 bits
#define CD_DATATRNS     (*(volatile uint32_t*)CD_DATA_PORT)

// HIRQ Flags
#define HIRQ_CMOK       0x0001  // Command dispatch possible
#define HIRQ_DRDY       0x0002  // Data ready
#define HIRQ_CSCT       0x0004  // 1 sector stored
#define HIRQ_ESEL       0x0040  // Selector setting finished
#define HIRQ_EHST       0x0080  // Host I/O finished
#define HIRQ_EFLS       0x0200  // File system processing finished

// CD Commands
#define CD_CMD_GET_STATUS       0x0000
#define CD_CMD_GET_TOC          0x0200
#define CD_CMD_INIT             0x0400
#define CD_CMD_OPEN             0x0500
#define CD_CMD_END_TRANS        0x0600
#define CD_CMD_PLAY             0x1000
#define CD_CMD_SEEK             0x1100
#define CD_CMD_GET_SUBCODE      0x2000
#define CD_CMD_SET_CDDEV        0x3000
#define CD_CMD_RESET_SELECTOR   0x4800
#define CD_CMD_SECTOR_COUNT     0x5100
#define CD_CMD_SECTOR_LENGTH    0x6000
#define CD_CMD_TAKE_SECTORS     0x6300  // Get, then delete
#define CD_CMD_ABORT_FILE       0x7500

#define POSITION_IS_FAD         0x800000
#define STATUS_REJECT           0xFF

// How often to look for something that takes at most a few milliseconds
#define MANY_TIMES              0x100000
#define READ_TIMEOUT_MS         10000

// ============================================================================
// CD Block State
// ============================================================================

// The table of contents: a long for each track, then the first and last track
// and the end of the disc
#define TOC_LONGS       102
#define TOC_FIRST       99
#define TOC_LAST        100
#define TOC_END         101
#define TOC_NONE        0xFFFFFFFF

typedef struct {
    bool initialized;
    uint8_t sector_mode;        // 0 is 2048 bytes, 1 is 2352
    CDError error;
    uint32_t toc[TOC_LONGS];
    uint32_t play_position;     // where audio was paused
    uint32_t play_fad_end;
    uint32_t directory;         // the current one: its first sector and size
    uint32_t directory_size;
} CDBlockState;

typedef struct {
    uint32_t fad, left;         // the sectors that are still to be read
    uint8_t *to;
    bool uses_dma;
    void (*callback)(bool success);
} CDRead;

static CDBlockState cd_state;
static CDRead cd_read;

// A sector of a directory
static uint32_t sector_buffer[CD_SECTOR_SIZE / 4];

typedef struct {
    uint16_t cr1, cr2, cr3, cr4;
} CDReply;

// ============================================================================
// Low-Level CD Block Functions
// ============================================================================

static bool cd_fail(CDError error) {
    cd_state.error = error;
    return false;
}

static bool cd_succeed(void) {
    cd_state.error = CD_ERR_OK;
    return true;
}

static bool cd_wait_hirq(uint16_t flag) {
    for (int i = 0; i < MANY_TIMES; i++) {
        if (CD_HIRQ & flag) return true;
    }
    return cd_fail(CD_ERR_TIMEOUT);
}

/**
 * Sends a command and reads the answer. `finishes` is the flag for the end of
 * what the command starts, or 0; it is cleared before.
 */
static bool cd_command(uint16_t cr1, uint16_t cr2, uint16_t cr3, uint16_t cr4, uint16_t finishes, CDReply *reply) {
    CDReply ignored;
    if (!reply) reply = &ignored;
    if (!cd_wait_hirq(HIRQ_CMOK)) return false;
    CD_HIRQ = ~(HIRQ_CMOK | finishes);
    CD_CR1 = cr1;
    CD_CR2 = cr2;
    CD_CR3 = cr3;
    CD_CR4 = cr4;
    if (!cd_wait_hirq(HIRQ_CMOK)) return false;
    // The last one has to be read last: it lets the next report in
    reply->cr1 = CD_CR1;
    reply->cr2 = CD_CR2;
    reply->cr3 = CD_CR3;
    reply->cr4 = CD_CR4;
    if (reply->cr1 >> 8 == STATUS_REJECT) return cd_fail(CD_ERR_NOT_READY);
    return !finishes || cd_wait_hirq(finishes);
}

// Counts frames on the display, as this also has to work without interrupts
typedef struct {
    uint32_t frames;
    bool in_vblank;
} CDTimer;

static uint32_t timer_ms(CDTimer *timer) {
    bool in_vblank = VDP2_TVSTAT & VDP2_STAT_VBLANK;
    if (in_vblank && !timer->in_vblank) timer->frames++;
    timer->in_vblank = in_vblank;
    return timer->frames * (saturn_is_pal() ? 20 : 16);
}

uint16_t cd_get_status(void) {
    CDReply reply;
    if (!cd_command(CD_CMD_GET_STATUS, 0, 0, 0, 0, &reply)) return CD_STATUS_FATAL;
    return reply.cr1 >> 8 & 0x0F;
}

bool cd_wait_ready(uint32_t timeout) {
    CDTimer timer = {0, false};
    for (;;) {
        uint16_t status = cd_get_status();
        if (status == CD_STATUS_FATAL) return cd_fail(CD_ERR_TIMEOUT);
        if (status != CD_STATUS_BUSY && status != CD_STATUS_SEEK && status != CD_STATUS_RETRY) return cd_succeed();
        if (timer_ms(&timer) > timeout && timeout) return cd_fail(CD_ERR_TIMEOUT);
    }
}

static bool cd_is_ready(void) {
    return cd_state.initialized || cd_fail(CD_ERR_NO_INIT);
}

// ============================================================================
// FAD (Frame Address) Conversion
// ============================================================================

uint32_t cd_msf_to_fad(uint8_t min, uint8_t sec, uint8_t frame) {
    // The time on the disc starts with the pregap, as the FAD does
    return (min * 60 + sec) * CD_FRAMES_PER_SEC + frame;
}

void cd_fad_to_msf(uint32_t fad, uint8_t *min, uint8_t *sec, uint8_t *frame) {
    *min = fad / (60 * CD_FRAMES_PER_SEC);
    *sec = fad / CD_FRAMES_PER_SEC % 60;
    *frame = fad % CD_FRAMES_PER_SEC;
}

// ============================================================================
// CD Block Initialization
// ============================================================================

static bool cd_read_toc(void) {
    if (!cd_command(CD_CMD_GET_TOC, 0, 0, 0, HIRQ_DRDY, NULL)) return false;
    for (int i = 0; i < TOC_LONGS; i++) {
        uint32_t high = CD_INFO_PORT;
        cd_state.toc[i] = high << 16 | CD_INFO_PORT;
    }
    return cd_command(CD_CMD_END_TRANS, 0, 0, 0, 0, NULL);
}

bool cd_init(void) {
    cd_state.initialized = false;
    cd_read.left = 0;
    cd_state.play_position = 0;

    // Stop what the boot ROM did last
    if (!cd_command(CD_CMD_ABORT_FILE, 0, 0, 0, HIRQ_EFLS, NULL)) return false;
    if (!cd_command(CD_CMD_END_TRANS, 0, 0, 0, 0, NULL)) return false;
    // Double speed, and 15 tries for each sector
    if (!cd_command(CD_CMD_INIT, 0, 0, 0x000F, HIRQ_ESEL, NULL)) return false;
    if (!cd_wait_ready(READ_TIMEOUT_MS)) return false;
    if (!cd_is_disc_present()) return cd_fail(CD_ERR_NO_DISC);

    if (!cd_read_toc()) return false;
    cd_state.initialized = true;
    cd_set_sector_size(0);

    // An audio disc has no files
    if (cd_get_disc_type() >= 2) cd_change_directory("/");
    return cd_succeed();
}

void cd_reset(void) {
    cd_abort();
    cd_command(CD_CMD_INIT, 0, 0, 0x000F, HIRQ_ESEL, NULL);
    cd_state.initialized = false;
}

void cd_eject(void) {
    cd_command(CD_CMD_OPEN, 0, 0, 0, 0, NULL);
    cd_state.initialized = false;
}

bool cd_is_disc_present(void) {
    uint16_t status = cd_get_status();
    return status != CD_STATUS_NO_DISC && status != CD_STATUS_OPEN && status != CD_STATUS_FATAL;
}

bool cd_is_playing(void) {
    return cd_get_status() == CD_STATUS_PLAY;
}

// ============================================================================
// CD Playback Control
// ============================================================================

// Plays the sectors from start_fad to the one before end_fad, once
static bool cd_play(uint32_t start_fad, uint32_t end_fad) {
    uint32_t start = POSITION_IS_FAD | start_fad, length = POSITION_IS_FAD | (end_fad - start_fad);
    return cd_command(CD_CMD_PLAY | start >> 16, start, length >> 16, length, 0, NULL);
}

bool cd_play_audio(uint32_t start_fad, uint32_t end_fad) {
    if (!cd_is_ready()) return false;
    if (start_fad >= end_fad) return cd_fail(CD_ERR_INVALID_PARAM);
    cd_state.play_position = start_fad;
    cd_state.play_fad_end = end_fad;
    return cd_play(start_fad, end_fad) && cd_succeed();
}

bool cd_play_track(uint8_t track) {
    CDTrackInfo info;
    return cd_get_track_info(track, &info) && cd_play_audio(info.fad_start, info.fad_end);
}

static bool cd_seek_position(uint32_t position) {
    return cd_command(CD_CMD_SEEK | position >> 16, position, 0, 0, 0, NULL);
}

void cd_pause(void) {
    if (!cd_is_ready() || !cd_is_playing()) return;
    // Going to where it is ends the playback
    cd_state.play_position = cd_get_current_fad();
    cd_seek_position(POSITION_IS_FAD | cd_state.play_position);
}

void cd_resume(void) {
    if (!cd_is_ready() || !cd_state.play_position || cd_state.play_position >= cd_state.play_fad_end) return;
    cd_play(cd_state.play_position, cd_state.play_fad_end);
}

void cd_stop(void) {
    if (!cd_is_ready()) return;
    cd_state.play_position = 0;
    cd_seek_position(0);        // which also stops the motor
}

void cd_set_volume(uint8_t volume) {
    // The sound chip mixes the CD in, at the effect level of slots 16 and 17
    SCSP_SLOT_REG(16, SCSP_SLOT_OUTPUT) = (SCSP_SLOT_REG(16, SCSP_SLOT_OUTPUT) & 0xFF1F) | (volume >> 5) << 5;
    SCSP_SLOT_REG(17, SCSP_SLOT_OUTPUT) = (SCSP_SLOT_REG(17, SCSP_SLOT_OUTPUT) & 0xFF1F) | (volume >> 5) << 5;
}

// ============================================================================
// CD Data Reading
// ============================================================================

bool cd_seek(uint32_t fad) {
    if (!cd_is_ready()) return false;
    return cd_seek_position(POSITION_IS_FAD | fad) && cd_succeed();
}

void cd_set_sector_size(uint8_t mode) {
    cd_state.sector_mode = mode ? 1 : 0;
    // The CD block numbers the sizes: 0 is 2048 and 3 is 2352
    cd_command(CD_CMD_SECTOR_LENGTH | (mode ? 3 : 0), 0, 0, 0, HIRQ_ESEL, NULL);
}

// The drive reads into the CD block's own memory, from where cd_read_step takes the sectors
static bool cd_read_start(uint32_t fad, void *buffer, uint32_t num_sectors, bool uses_dma, void (*callback)(bool)) {
    if (!cd_is_ready()) return false;
    if (!buffer || ((uint32_t)buffer & 3) || !num_sectors || cd_read.left) return cd_fail(CD_ERR_INVALID_PARAM);
    // Forget all sectors, and have those that come go into buffer 0
    if (!cd_command(CD_CMD_RESET_SELECTOR | 0xFC, 0, 0, 0, HIRQ_ESEL, NULL)) return false;
    if (!cd_command(CD_CMD_SET_CDDEV, 0, 0, 0, HIRQ_ESEL, NULL)) return false;
    if (!cd_play(fad, fad + num_sectors)) return false;
    cd_read.fad = fad;
    cd_read.left = num_sectors;
    cd_read.to = buffer;
    cd_read.uses_dma = uses_dma;
    cd_read.callback = callback;
    return cd_succeed();
}

// Takes the sectors that have arrived. Returns false if something went wrong.
static bool cd_read_step(void) {
    CDReply reply;
    if (!cd_command(CD_CMD_SECTOR_COUNT, 0, 0, 0, 0, &reply)) return false;
    uint32_t ready = reply.cr4, size = cd_state.sector_mode ? CD_RAW_SECTOR_SIZE : CD_SECTOR_SIZE;
    if (!ready) {
        uint16_t status = reply.cr1 >> 8 & 0x0F;
        if (status == CD_STATUS_OPEN || status == CD_STATUS_NO_DISC) return cd_fail(CD_ERR_NO_DISC);
        return (status != CD_STATUS_ERROR && status != CD_STATUS_FATAL) || cd_fail(CD_ERR_READ_ERROR);
    }
    for (; ready && cd_read.left; ready--) {
        if (!cd_command(CD_CMD_TAKE_SECTORS, 0, 0, 1, HIRQ_DRDY, NULL)) return false;
        if (cd_read.uses_dma && scu_dma_read_port(SCU_DMA_CH0, CD_DATA_PORT, cd_read.to, size)) {
            scu_dma_wait(SCU_DMA_CH0);
        } else {
            uint32_t *to = (uint32_t *)cd_read.to;
            for (uint32_t i = 0; i < size / 4; i++) to[i] = CD_DATATRNS;
        }
        if (!cd_command(CD_CMD_END_TRANS, 0, 0, 0, 0, NULL)) return false;
        cd_read.to += size;
        cd_read.fad++;
        cd_read.left--;
    }
    return true;
}

static bool cd_read_all(uint32_t fad, void *buffer, uint32_t num_sectors, bool uses_dma) {
    if (!cd_read_start(fad, buffer, num_sectors, uses_dma, NULL)) return false;
    CDTimer timer = {0, false};
    while (cd_read.left) {
        uint32_t left = cd_read.left;
        bool failed = !cd_read_step();
        if (cd_read.left < left) timer.frames = 0;
        if (!failed && timer_ms(&timer) > READ_TIMEOUT_MS) failed = !cd_fail(CD_ERR_TIMEOUT);
        if (failed) {
            cd_read.left = 0;
            return false;
        }
    }
    return cd_succeed();
}

bool cd_read_sector(uint32_t fad, void *buffer, uint32_t num_sectors) {
    return cd_read_all(fad, buffer, num_sectors, false);
}

bool cd_read_sector_dma(uint32_t fad, void *buffer, uint32_t num_sectors) {
    return cd_read_all(fad, buffer, num_sectors, true);
}

bool cd_read_sector_async(uint32_t fad, void *buffer, uint32_t num_sectors,
                          void (*callback)(bool success)) {
    return cd_read_start(fad, buffer, num_sectors, false, callback);
}

bool cd_update(void) {
    if (!cd_read.left) return false;
    bool success = cd_read_step();
    if (success && cd_read.left) return true;
    cd_read.left = 0;
    if (success) cd_succeed();
    if (cd_read.callback) cd_read.callback(success);
    return cd_read.left != 0;       // the callback may start another one
}

void cd_abort(void) {
    cd_read.left = 0;
    cd_command(CD_CMD_ABORT_FILE, 0, 0, 0, HIRQ_EFLS, NULL);
    cd_command(CD_CMD_END_TRANS, 0, 0, 0, 0, NULL);
}

// ============================================================================
// File System Functions
// ============================================================================
// These read the directories of the ISO 9660 file system on the disc.

#define VOLUME_SECTOR   (CD_FAD_START + 16)     // describes the disc
#define ROOT_RECORD     156                     // where that has the root directory

// Numbers in a record are there twice; the second one is big-endian, but not aligned
static uint32_t read_long(const uint8_t *from) {
    return (uint32_t)from[0] << 24 | (uint32_t)from[1] << 16 | (uint32_t)from[2] << 8 | from[3];
}

static bool cd_read_volume(void) {
    if (!cd_read_sector(VOLUME_SECTOR, sector_buffer, 1)) return false;
    return memcmp((uint8_t *)sector_buffer + 1, "CD001", 5) == 0 || cd_fail(CD_ERR_READ_ERROR);
}

static char to_upper(char c) { return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c; }

static bool same_name(const char *name, const char *text, int length) {
    for (int i = 0; i < length; i++) {
        if (to_upper(name[i]) != to_upper(text[i])) return false;
    }
    return !name[length];
}

static void read_record(const uint8_t *record, CDFileInfo *info) {
    int length = record[32] > 31 ? 31 : record[32];
    memset(info, 0, sizeof(*info));
    for (int i = 0; i < length && record[33 + i] != ';'; i++) info->name[i] = record[33 + i];
    // A name without an extension ends with the dot on some discs
    length = strlen(info->name);
    if (length > 1 && info->name[length - 1] == '.') info->name[length - 1] = 0;
    // The directory itself and the one it is in have the names 0 and 1
    if (record[32] == 1 && record[33] < 2) strcpy(info->name, record[33] ? ".." : ".");
    info->fad = read_long(record + 6) + CD_FAD_START;
    info->size = read_long(record + 14);
    info->flags = record[25];
    info->unit = record[26];
    info->gap = record[27];
}

/**
 * Goes through a directory: stops at the entry with the given name, or calls the
 * function for each one. Returns how many it found, or -1 for an error.
 */
static int cd_walk(uint32_t fad, uint32_t size, const char *name, int length, CDFileInfo *info,
                   void (*callback)(const CDFileInfo *info)) {
    int found = 0;
    for (uint32_t sector = 0; sector < CD_BYTES_TO_SECTORS(size); sector++) {
        bool is_read = false;
        for (int at = 0; at < CD_SECTOR_SIZE;) {
            // Again after a callback, which may have read something else
            if (!is_read && !cd_read_sector(fad + sector, sector_buffer, 1)) return -1;
            is_read = true;
            const uint8_t *record = (const uint8_t *)sector_buffer + at;
            int next = at + record[0];
            if (record[0] < 34 || next > CD_SECTOR_SIZE) break;     // no record goes over the end of a sector
            read_record(record, info);
            at = next;
            if (name) {
                if (same_name(info->name, name, length)) return 1;
                continue;
            }
            found++;
            if (callback) {
                callback(info);
                is_read = false;
            }
        }
    }
    return found;
}

// Finds the directory or file that a path leads to
static bool cd_find(const char *path, CDFileInfo *info) {
    memset(info, 0, sizeof(*info));
    info->flags = CD_FILE_DIRECTORY;
    info->fad = cd_state.directory;
    info->size = cd_state.directory_size;
    if (*path == '/') {
        if (!cd_read_volume()) return false;
        read_record((const uint8_t *)sector_buffer + ROOT_RECORD, info);
    }
    for (;;) {
        while (*path == '/') path++;
        if (!*path) return true;
        if (!(info->flags & CD_FILE_DIRECTORY)) return cd_fail(CD_ERR_FILE_NOT_FOUND);
        int length = 0;
        while (path[length] && path[length] != '/') length++;
        int found = cd_walk(info->fad, info->size, path, length, info, NULL);
        if (found < 0) return false;
        if (!found) return cd_fail(CD_ERR_FILE_NOT_FOUND);
        path += length;
    }
}

bool cd_change_directory(const char *path) {
    CDFileInfo info;
    if (!cd_is_ready()) return false;
    if (!path) return cd_fail(CD_ERR_INVALID_PARAM);
    if (!cd_find(path, &info)) return false;
    if (!(info.flags & CD_FILE_DIRECTORY)) return cd_fail(CD_ERR_FILE_NOT_FOUND);
    cd_state.directory = info.fad;
    cd_state.directory_size = info.size;
    return cd_succeed();
}

bool cd_get_file_info(const char *filename, CDFileInfo *info) {
    if (!cd_is_ready()) return false;
    if (!filename || !*filename || !info) return cd_fail(CD_ERR_INVALID_PARAM);
    return cd_find(filename, info) && cd_succeed();
}

bool cd_read_file(const char *filename, void *buffer, uint32_t *size) {
    CDFileInfo info;
    if (!cd_get_file_info(filename, &info)) return false;
    if (!buffer || (info.flags & CD_FILE_DIRECTORY)) return cd_fail(CD_ERR_INVALID_PARAM);

    // Whole sectors at once, and the last one apart: the buffer may end with the file
    uint32_t sectors = info.size / CD_SECTOR_SIZE, rest = info.size % CD_SECTOR_SIZE;
    if (sectors && !cd_read_sector(info.fad, buffer, sectors)) return false;
    if (rest) {
        if (!cd_read_sector(info.fad + sectors, sector_buffer, 1)) return false;
        memcpy((uint8_t *)buffer + CD_SECTORS_TO_BYTES(sectors), sector_buffer, rest);
    }
    if (size) *size = info.size;
    return cd_succeed();
}

int cd_list_files(void (*callback)(const CDFileInfo *info)) {
    CDFileInfo info;
    if (!cd_is_ready()) return 0;
    int found = cd_walk(cd_state.directory, cd_state.directory_size, NULL, 0, &info, callback);
    return found < 0 ? 0 : found;
}

// ============================================================================
// Table of Contents
// ============================================================================

static uint8_t toc_track(int entry) { return cd_state.toc[entry] >> 16 & 0xFF; }

uint8_t cd_get_num_tracks(void) {
    if (!cd_is_ready() || cd_state.toc[TOC_FIRST] == TOC_NONE) return 0;
    return toc_track(TOC_LAST) - toc_track(TOC_FIRST) + 1;
}

bool cd_get_track_info(uint8_t track, CDTrackInfo *info) {
    if (!cd_is_ready()) return false;
    if (!track || track > 99 || !info || cd_state.toc[track - 1] == TOC_NONE) return cd_fail(CD_ERR_INVALID_PARAM);
    uint32_t entry = cd_state.toc[track - 1];
    uint32_t next = track == toc_track(TOC_LAST) || track == 99 ? cd_state.toc[TOC_END] : cd_state.toc[track];
    info->track_number = track;
    info->control = entry >> 28;
    info->adr = entry >> 24 & 0x0F;
    info->fad_start = entry & 0xFFFFFF;
    info->fad_end = next & 0xFFFFFF;
    info->is_data = info->control & CD_CTRL_DATA;
    info->is_audio = !info->is_data;
    return cd_succeed();
}

bool cd_is_audio_track(uint8_t track) {
    CDTrackInfo info;
    return cd_get_track_info(track, &info) && info.is_audio;
}

bool cd_is_data_track(uint8_t track) {
    CDTrackInfo info;
    return cd_get_track_info(track, &info) && info.is_data;
}

// ============================================================================
// CD Status and Information
// ============================================================================

uint32_t cd_get_current_fad(void) {
    CDReply reply;
    if (!cd_command(CD_CMD_GET_STATUS, 0, 0, 0, 0, &reply)) return 0;
    return (uint32_t)(reply.cr3 & 0xFF) << 16 | reply.cr4;
}

void cd_get_current_msf(uint8_t *min, uint8_t *sec, uint8_t *frame) {
    cd_fad_to_msf(cd_get_current_fad(), min, sec, frame);
}

static uint8_t from_bcd(uint8_t value) { return (value >> 4) * 10 + (value & 15); }

bool cd_get_subcode_q(CDSubcodeQ *subcode) {
    uint8_t data[10];
    if (!cd_is_ready()) return false;
    if (!subcode) return cd_fail(CD_ERR_INVALID_PARAM);
    if (!cd_command(CD_CMD_GET_SUBCODE, 0, 0, 0, HIRQ_DRDY, NULL)) return false;
    for (int i = 0; i < 10; i += 2) {
        uint16_t word = CD_INFO_PORT;
        data[i] = word >> 8;
        data[i + 1] = word & 0xFF;
    }
    if (!cd_command(CD_CMD_END_TRANS, 0, 0, 0, 0, NULL)) return false;
    subcode->control_adr = data[0];
    subcode->track_number = from_bcd(data[1]);
    subcode->index = from_bcd(data[2]);
    subcode->min = from_bcd(data[3]);
    subcode->sec = from_bcd(data[4]);
    subcode->frame = from_bcd(data[5]);
    subcode->abs_min = from_bcd(data[7]);
    subcode->abs_sec = from_bcd(data[8]);
    subcode->abs_frame = from_bcd(data[9]);
    return cd_succeed();
}

void cd_get_disc_info(char *title, uint32_t *total_time) {
    if (title) *title = 0;
    if (total_time) *total_time = 0;
    if (!cd_is_ready()) return;

    if (title && cd_get_disc_type() >= 2 && cd_read_volume()) {
        memcpy(title, (uint8_t *)sector_buffer + 40, 32);
        int length = 32;
        while (length && title[length - 1] == ' ') length--;
        title[length] = 0;
    }
    if (total_time) {
        *total_time = ((cd_state.toc[TOC_END] & 0xFFFFFF) - CD_FAD_START) / CD_FRAMES_PER_SEC;
    }
}

uint8_t cd_get_disc_type(void) {
    if (!cd_is_ready() || !cd_is_disc_present()) return 0;
    bool has_audio = false, has_data = false;
    for (int track = 1; track <= 99; track++) {
        uint32_t entry = cd_state.toc[track - 1];
        if (entry == TOC_NONE) continue;
        if (entry >> 28 & CD_CTRL_DATA) has_data = true;
        else has_audio = true;
    }
    return has_data ? (has_audio ? 3 : 2) : has_audio;
}

CDError cd_get_last_error(void) {
    return cd_state.error;
}

const char* cd_get_error_string(CDError error) {
    switch (error) {
        case CD_ERR_OK:             return "No error";
        case CD_ERR_NO_DISC:        return "No disc";
        case CD_ERR_NOT_READY:      return "The CD block refused the command";
        case CD_ERR_INVALID_PARAM:  return "Invalid parameter";
        case CD_ERR_READ_ERROR:     return "Read error";
        case CD_ERR_SEEK_ERROR:     return "Seek error";
        case CD_ERR_TIMEOUT:        return "Timeout";
        case CD_ERR_FILE_NOT_FOUND: return "File not found";
        case CD_ERR_NO_INIT:        return "cd_init was not called";
    }
    return "Unknown error";
}
