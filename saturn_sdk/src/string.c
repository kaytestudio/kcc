// ============================================================================
// saturn_sdk/src/string.c - The part of the C library that kcc and the SDK need
// ============================================================================
#include <stddef.h>
#include <stdint.h>

// Four bytes at a time where the addresses allow it
void *memset(void *to, int value, size_t size) {
    unsigned char *d = to;
    while (size && ((uintptr_t)d & 3)) {
        *d++ = value;
        size--;
    }
    uint32_t word = (unsigned char)value * 0x01010101u;
    for (; size >= 4; size -= 4, d += 4) *(uint32_t *)d = word;
    while (size--) *d++ = value;
    return to;
}

void *memcpy(void *to, const void *from, size_t size) {
    unsigned char *d = to;
    const unsigned char *s = from;
    if ((((uintptr_t)d ^ (uintptr_t)s) & 3) == 0) {
        while (size && ((uintptr_t)d & 3)) {
            *d++ = *s++;
            size--;
        }
        for (; size >= 4; size -= 4, d += 4, s += 4) *(uint32_t *)d = *(const uint32_t *)s;
    }
    while (size--) *d++ = *s++;
    return to;
}

void *memmove(void *to, const void *from, size_t size) {
    unsigned char *d = to;
    const unsigned char *s = from;
    if (d <= s || d >= s + size) return memcpy(to, from, size);
    while (size--) d[size] = s[size];
    return to;
}

int memcmp(const void *a, const void *b, size_t size) {
    const unsigned char *x = a, *y = b;
    for (; size; size--, x++, y++) {
        if (*x != *y) return *x - *y;
    }
    return 0;
}

size_t strlen(const char *text) {
    size_t length = 0;
    while (text[length]) length++;
    return length;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t size) {
    for (; size; size--, a++, b++) {
        if (*a != *b || !*a) return (unsigned char)*a - (unsigned char)*b;
    }
    return 0;
}

char *strcpy(char *to, const char *from) {
    char *d = to;
    while ((*d++ = *from++)) { }
    return to;
}

char *strncpy(char *to, const char *from, size_t size) {
    size_t i = 0;
    for (; i < size && from[i]; i++) to[i] = from[i];
    for (; i < size; i++) to[i] = 0;
    return to;
}
