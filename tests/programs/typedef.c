// Typedef names wherever a type can appear, and the names that hide them.
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>

typedef unsigned char byte;
typedef unsigned long long uint64_t;    // repeats the header's own
typedef const char *string, letter;
typedef int number, *number_ptr, triple[3];
typedef number again;
typedef number number;                  // allowed when nothing changes
typedef struct { int a; } unused_struct;
typedef enum { RED, GREEN } unused_enum;
typedef int (*unused_function)(int, byte *);
typedef long unused_function_type(string);

byte table[4] = {1, 2, 300 & 255, (byte)-1};
static string greeting = "hello";
triple global_triple = {7, 8, 9};
uint32_t flags = 0xf0f0f0f0;
number_ptr nothing = 0;

number_ptr pick(triple values, size_t index) { return &values[index]; }
number add(number a, again);
number add(number a, again b) { return a + b; }
byte low(uint16_t word) { return word; }

int hide(int number, long byte) {
    // Both are variables here, so this multiplies
    return number * byte + (number) - (byte);
}

int main() {
    triple local = {1, 2, 3};
    number_ptr p = local, q = pick(local, 2);
    letter c = 'x';
    printf("%s %c %d %d %d\n", greeting, c, table[2], table[3], low(0x1234));
    printf("%d %d %d\n", *p, *q, (number)(q - p));
    printf("%d %d %d %d\n", (int)sizeof(byte), (int)sizeof(triple), (int)sizeof(number_ptr), (int)sizeof(byte *));
    *pick(global_triple, 1) = 80;
    printf("%d %d %d %d\n", global_triple[1], add(2, 3), hide(6, 7), nothing == 0);

    typedef short number_local;
    number_local small = 70000;
    {
        typedef unsigned number;        // a different type inside this block
        number big = -1;
        int byte = 5;
        byte *= 2;
        printf("%d %d\n", big > 0, byte);
    }
    number negative = -1;
    printf("%d %d\n", small, negative < 0);
    for (byte byte = 250; byte > 3; byte++) negative -= 1;
    for (const size_t *s = 0; negative < 0; negative = (byte)256) printf("%d\n", s == 0);
    printf("%d %d\n", negative, (byte)-1);

    flags |= 0x0f; flags &= ~0xf0u; flags ^= 0xffff0000;
    printf("%x ", flags);
    flags <<= 4; flags >>= 2;
    printf("%x\n", flags);
    int s = -64;
    s >>= 3; s <<= 1; s |= 1; s ^= 3; s &= 0xff;
    table[0] <<= 9; table[1] |= s;
    printf("%d %d %d\n", s, table[0], table[1]);
    uint8_t bits = 0x81;
    bits <<= 1;
    int i = 0;
    local[i++] |= 8; local[i++] <<= 2;
    printf("%d %d %d %d\n", bits, i, local[0], local[1]);
    return 1 << 2 >> 1;
}
