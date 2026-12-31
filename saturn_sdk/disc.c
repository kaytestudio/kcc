// ============================================================================
// saturn_sdk/disc.c - Makes a Sega Saturn disc image (runs on this computer)
// ============================================================================
// The image has what starts the disc in sectors 0 to 15, and then an ISO 9660
// file system, whose first file is the program: 0.BIN.
#include <ctype.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define SECTOR          2048
#define PROGRAM_NAME    "0.BIN"
#define LOAD_ADDRESS    0x06004000      // as in saturn.ld
#define MOST_SIZE       0xFC000
#define MOST_ENTRIES    4096
#define MOST_DEPTH      8

// The start of the disc, which the boot ROM loads to 0x06002000
#define BOOT_SIZE       0x1800
#define SECURITY        0x100
#define SECURITY_SIZE   0xD00
#define AREAS           0xE00           // where emulators without a boot ROM start
#define AREA_SIZE       0x20

typedef struct {
    char name[13], *path;
    bool is_folder;
    int parent, depth, number;          // number in the path table, for a folder
    uint32_t sector, size;
} Entry;

static Entry entries[MOST_ENTRIES];     // the root is the first
static int entry_count = 1, folders[MOST_ENTRIES], folder_count;
static uint8_t *image;
static uint32_t sectors;
static struct tm now;

static void fail(const char *message, const char *what) {
    fprintf(stderr, "disc: %s%s%s\n", message, *what ? ": " : "", what);
    exit(1);
}

static uint8_t *read_file(const char *path, uint32_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) fail("cannot open", path);
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    rewind(file);
    if (length < 0 || length > 700 * 1024 * 1024) fail("does not fit on a CD", path);
    uint8_t *data = malloc((size_t)length + 1);
    if (!data || fread(data, 1, (size_t)length, file) != (size_t)length) fail("cannot read", path);
    fclose(file);
    *size = (uint32_t)length;
    return data;
}

// ---- What is on the disc ----

// Names of the simplest kind of ISO 9660: 8 characters, a dot and 3 more
static void set_name(Entry *entry, const char *name, const char *path) {
    const char *dot = strchr(name, '.');
    size_t before = dot ? (size_t)(dot - name) : strlen(name), after = dot ? strlen(dot + 1) : 0;
    bool ok = before >= 1 && before <= 8 && after <= 3 && !(entry->is_folder && dot);
    for (const char *c = name; ok && *c; c++) ok = isalnum((unsigned char)*c) || *c == '_' || c == dot;
    if (!ok) fail("the name has to be like FILENAME.EXT, with letters, digits and _", path);
    for (size_t i = 0; name[i]; i++) entry->name[i] = (char)toupper((unsigned char)name[i]);
    if (dot && !after) entry->name[before] = 0;
}

static int by_name(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    return strcmp(x->name, y->name);
}

static void add_folder(int folder, const char *path) {
    if (entries[folder].depth >= MOST_DEPTH) fail("too many folders in folders", path);
    DIR *dir = opendir(path);
    if (!dir) fail("cannot open the folder", path);
    int first = entry_count;
    for (struct dirent *item; (item = readdir(dir));) {
        if (item->d_name[0] == '.') continue;
        if (entry_count == MOST_ENTRIES) fail("too many files", "");
        Entry *entry = &entries[entry_count++];
        size_t length = strlen(path) + strlen(item->d_name) + 2;
        entry->path = malloc(length);
        snprintf(entry->path, length, "%s/%s", path, item->d_name);
        struct stat info;
        if (stat(entry->path, &info)) fail("cannot open", entry->path);
        entry->is_folder = S_ISDIR(info.st_mode);
        if (!entry->is_folder && !S_ISREG(info.st_mode)) fail("not a file", entry->path);
        if (info.st_size > 700 * 1024 * 1024) fail("does not fit on a CD", entry->path);
        entry->size = (uint32_t)info.st_size;
        entry->parent = folder;
        entry->depth = entries[folder].depth + 1;
        set_name(entry, item->d_name, entry->path);
        if (folder == 0 && strcmp(entry->name, PROGRAM_NAME) <= 0) fail("only the program can come before all other names", entry->path);
    }
    closedir(dir);
    int last = entry_count;
    qsort(entries + first, (size_t)(last - first), sizeof(Entry), by_name);
    for (int i = first; i < last; i++) {
        if (i > first && !strcmp(entries[i].name, entries[i - 1].name)) fail("two files have the same name", entries[i].path);
    }
    for (int i = first; i < last; i++) {
        if (entries[i].is_folder) add_folder(i, entries[i].path);
    }
}

// ---- ISO 9660 ----

static void little(uint8_t *to, uint32_t value, int size) {
    for (int i = 0; i < size; i++) to[i] = (uint8_t)(value >> 8 * i);
}

static void big(uint8_t *to, uint32_t value, int size) {
    for (int i = 0; i < size; i++) to[i] = (uint8_t)(value >> 8 * (size - 1 - i));
}

static void both(uint8_t *to, uint32_t value, int size) {
    little(to, value, size);
    big(to + size, value, size);
}

static void text(uint8_t *to, const char *from, size_t size) {
    size_t length = strlen(from);
    for (size_t i = 0; i < size; i++) to[i] = i < length ? (uint8_t)toupper((unsigned char)from[i]) : ' ';
}

// The entry's name on the disc: a file's always has a dot and a version
static int disc_name(const Entry *entry, char *to) {
    if (entry->is_folder) return snprintf(to, 20, "%s", entry->name);
    return snprintf(to, 20, "%s%s;1", entry->name, strchr(entry->name, '.') ? "" : ".");
}

// Returns the size. With `to` NULL that is all.
static uint32_t record(uint8_t *to, const Entry *entry, const char *name, int length) {
    uint32_t size = (uint32_t)(33 + length + 1) & ~1u;
    if (!to) return size;
    to[0] = (uint8_t)size;
    both(to + 2, entry->sector, 4);
    both(to + 10, entry->size, 4);
    to[18] = (uint8_t)now.tm_year;
    to[19] = (uint8_t)(now.tm_mon + 1);
    to[20] = (uint8_t)now.tm_mday;
    to[21] = (uint8_t)now.tm_hour;
    to[22] = (uint8_t)now.tm_min;
    to[23] = (uint8_t)now.tm_sec;
    to[25] = entry->is_folder ? 2 : 0;
    both(to + 28, 1, 2);
    to[32] = (uint8_t)length;
    memcpy(to + 33, name, (size_t)length);
    return size;
}

// The size of a folder on the disc, or also writes it
static uint32_t folder(int index, uint8_t *to) {
    uint32_t at = record(to, &entries[index], "\0", 1);
    at += record(to ? to + at : NULL, &entries[entries[index].parent], "\1", 1);
    for (int i = 1; i < entry_count; i++) {
        if (entries[i].parent != index) continue;
        char name[20];
        int length = disc_name(&entries[i], name);
        uint32_t size = record(NULL, &entries[i], name, length);
        if (at % SECTOR + size > SECTOR) at = (at / SECTOR + 1) * SECTOR;       // no record goes over the end of a sector
        record(to ? to + at : NULL, &entries[i], name, length);
        at += size;
    }
    return (at + SECTOR - 1) / SECTOR * SECTOR;
}

static uint32_t path_table(uint8_t *to, bool is_big) {
    uint32_t at = 0;
    for (int i = 0; i < folder_count; i++) {
        const Entry *entry = &entries[folders[i]];
        uint32_t length = i ? (uint32_t)strlen(entry->name) : 1;
        if (to) {
            void (*number)(uint8_t *, uint32_t, int) = is_big ? big : little;
            to[at] = (uint8_t)length;
            number(to + at + 2, entry->sector, 4);
            number(to + at + 6, (uint32_t)entries[entry->parent].number, 2);
            memcpy(to + at + 8, entry->name, length);
        }
        at += 8 + ((length + 1) & ~1u);
    }
    return at;
}

static void write_volume(uint8_t *volume, const char *title, uint32_t table_size, uint32_t table, uint32_t table_sectors) {
    memcpy(volume, "\1CD001\1", 7);
    text(volume + 8, "SEGA SEGASATURN", 32);
    char name[33];
    snprintf(name, sizeof(name), "%s", title);
    for (char *c = name; *c; c++) if (!isalnum((unsigned char)*c)) *c = '_';
    text(volume + 40, name, 32);
    both(volume + 80, sectors, 4);
    both(volume + 120, 1, 2);
    both(volume + 124, 1, 2);
    both(volume + 128, SECTOR, 2);
    both(volume + 132, table_size, 4);
    little(volume + 140, table, 4);
    big(volume + 148, table + table_sectors, 4);
    record(volume + 156, &entries[0], "\0", 1);
    memset(volume + 190, ' ', 813 - 190);
    char date[40];
    snprintf(date, sizeof(date), "%04d%02d%02d%02d%02d%02d00", now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec);
    memcpy(volume + 813, date, 16);
    memcpy(volume + 830, date, 16);
    memset(volume + 847, '0', 16);
    memset(volume + 864, '0', 16);
    volume[881] = 1;
    memcpy(volume + SECTOR, "\377CD001\1", 7);
}

// ---- The start of the disc ----

static void write_boot(uint8_t *boot, const char *title) {
    static const char areas[4][29] = {
        "For JAPAN.                  ", "For TAIWAN and PHILIPINES.  ", "For USA and CANADA.         ", "For EUROPE.                 "};
    static const uint16_t start[] = {
        0xE0F0,             // mov #0xF0,r0
        0x600C,             // extu.b r0,r0
        0x400E,             // ldc r0,sr        no interrupts
        0xD102,             // mov.l address,r1
        0x412B, 0x0009,     // jmp @r1; nop
        0x0009, 0x0009,
        LOAD_ADDRESS >> 16, LOAD_ADDRESS & 0xFFFF};
    char date[40];
    snprintf(date, sizeof(date), "%04d%02d%02d", now.tm_year + 1900, now.tm_mon + 1, now.tm_mday);
    text(boot, "SEGA SEGASATURN", 16);
    text(boot + 0x10, "SEGA TP KCC", 16);
    text(boot + 0x20, "T-00000G", 10);
    text(boot + 0x2A, "V1.000", 6);
    text(boot + 0x30, date, 8);
    text(boot + 0x38, "CD-1/1", 8);
    text(boot + 0x40, "JTUE", 16);
    text(boot + 0x50, "J", 16);             // needs a control pad
    text(boot + 0x60, title, 112);
    big(boot + 0xE0, BOOT_SIZE, 4);
    big(boot + 0xE4, 0x06002000, 4);        // stacks until the program has its own
    big(boot + 0xEC, 0x06001000, 4);
    big(boot + 0xF0, LOAD_ADDRESS, 4);
    big(boot + 0xF4, 0, 4);                 // load all of the program

    // A block for each area jumps to the next, and the last one to what starts the program
    for (int i = 0; i < 4; i++) {
        big(boot + AREAS + i * AREA_SIZE, 0xA00E0009, 4);   // bra; nop
        memcpy(boot + AREAS + i * AREA_SIZE + 4, areas[i], 28);
    }
    for (size_t i = 0; i < sizeof(start) / sizeof(start[0]); i++) big(boot + AREAS + 4 * AREA_SIZE + i * 2, start[i], 2);
}

// From a file with only the code, or from the start of a disc or its image
static void add_security_code(uint8_t *boot, const char *path) {
    static const uint8_t sync[12] = {0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0};
    uint8_t data[16 + 2 * 2352] = {0};
    FILE *file = fopen(path, "rb");
    if (!file) fail("cannot open", path);
    size_t size = fread(data, 1, sizeof(data), file);
    fclose(file);
    if (size == SECURITY_SIZE) {
        memcpy(boot + SECURITY, data, SECURITY_SIZE);
        return;
    }
    if (size >= sizeof(data) - 16 && !memcmp(data, sync, 12)) {     // whole sectors, with 16 bytes before the data
        memmove(data, data + 16, SECTOR);
        memmove(data + SECTOR, data + 2352 + 16, SECTOR);
    }
    if (size < AREAS || memcmp(data, "SEGA SEGASATURN ", 16)) fail("has no security code of a Saturn disc", path);
    memcpy(boot + SECURITY, data + SECURITY, SECURITY_SIZE);
}

int main(int count, char **args) {
    const char *title = NULL, *files = NULL, *security = NULL;
    int at = 1;
    for (; at + 1 < count && args[at][0] == '-'; at += 2) {
        if (!strcmp(args[at], "-n")) title = args[at + 1];
        else if (!strcmp(args[at], "-f")) files = args[at + 1];
        else if (!strcmp(args[at], "-s")) security = args[at + 1];
        else break;
    }
    if (count - at != 2 || args[at][0] == '-') {
        fprintf(stderr, "Usage: %s [options] <program.bin> <image without .iso>\n"
            "  -n <title>   the title of the disc\n"
            "  -f <folder>  files to put on the disc, with the folders in it\n"
            "  -s <file>    take the security code from this file: IP.BIN or the image of a Saturn disc\n", args[0]);
        return 2;
    }
    const char *name = args[at + 1], *base = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
    if (!title) title = base;
    time_t seconds = time(NULL);
    now = *gmtime(&seconds);

    // The program is the first file in the root folder, as that is what the boot ROM loads
    entries[0].is_folder = true;
    entries[1].path = args[at];
    entries[1].depth = 1;
    strcpy(entries[1].name, PROGRAM_NAME);
    entry_count = 2;
    free(read_file(args[at], &entries[1].size));
    if (!entries[1].size || entries[1].size > MOST_SIZE) fail("not the size of a program", args[at]);
    if (files) add_folder(0, files);

    // Folders by depth, then in the order of their parents
    folders[folder_count++] = 0;
    entries[0].number = 1;
    for (int i = 0; i < folder_count; i++) {
        for (int j = 1; j < entry_count; j++) {
            if (entries[j].parent != folders[i] || !entries[j].is_folder) continue;
            folders[folder_count++] = j;
            entries[j].number = folder_count;
        }
    }

    uint32_t table_size = path_table(NULL, false), table = 18, table_sectors = (table_size + SECTOR - 1) / SECTOR;
    sectors = table + 2 * table_sectors;
    for (int i = 0; i < folder_count; i++) {
        Entry *entry = &entries[folders[i]];
        entry->sector = sectors;
        entry->size = folder(folders[i], NULL);
        sectors += entry->size / SECTOR;
    }
    for (int i = 1; i < entry_count; i++) {
        if (entries[i].is_folder) continue;
        entries[i].sector = sectors;
        sectors += (entries[i].size + SECTOR - 1) / SECTOR;
        if (sectors > 330000) fail("the files don't fit on a CD", "");
    }
    // Drives read ahead, so 2 seconds follow the last file. A track has at least 4.
    sectors += 150;
    if (sectors < 300) sectors = 300;

    image = calloc(sectors, SECTOR);
    if (!image) fail("not enough memory", "");
    write_boot(image, title);
    if (security) add_security_code(image, security);
    write_volume(image + 16 * SECTOR, title, table_size, table, table_sectors);
    path_table(image + table * SECTOR, false);
    path_table(image + (table + table_sectors) * SECTOR, true);
    for (int i = 0; i < folder_count; i++) folder(folders[i], image + entries[folders[i]].sector * SECTOR);
    for (int i = 1; i < entry_count; i++) {
        if (entries[i].is_folder) continue;
        uint32_t size;
        uint8_t *data = read_file(entries[i].path, &size);
        if (size != entries[i].size) fail("changed while the image was made", entries[i].path);
        memcpy(image + entries[i].sector * SECTOR, data, size);
        free(data);
    }

    // The .cue file tells what the .iso file is; some programs only open that
    size_t length = strlen(name) + 5;
    char *path = malloc(length);
    snprintf(path, length, "%s.iso", name);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(image, SECTOR, sectors, file) != sectors || fclose(file)) fail("cannot write", path);
    snprintf(path, length, "%s.cue", name);
    file = fopen(path, "w");
    if (!file || fprintf(file, "FILE \"%s.iso\" BINARY\n  TRACK 01 MODE1/2048\n    INDEX 01 00:00:00\n", base) < 0 || fclose(file)) fail("cannot write", path);
    printf("%s.iso: %u sectors, %d files\n", name, sectors, entry_count - folder_count);
    if (!security) printf("It has no security code: only emulators that run without a Saturn's boot ROM can start it.\n");
    return 0;
}
