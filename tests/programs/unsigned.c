// Unsigned, signed and short integers, and what happens when they are mixed.
#include <stdio.h>
#include <string.h>

unsigned char bytes[4] = {250, 255, 0x7f, 1};
unsigned short words[] = {65535, 0x8000, 1};
short shorts[3] = {-1, 32767, (short)40000};
unsigned int big = 4000000000u;
unsigned long huge = 0xfedcba9876543210UL;
long folded = (unsigned char)300 + (1u - 2u) / 2;
unsigned long top = 1UL << 63;
signed char sc = -3;
unsigned char text[] = "caf\xe9";

unsigned char to_uchar(int x) { return x; }
unsigned short to_ushort(int x) { return x; }
short to_short(int x) { return x; }
unsigned to_uint(long x) { return x; }

// Enough arguments to pass some on the stack, in every size
unsigned long sum(unsigned char a, short b, unsigned short c, unsigned d, long e, signed char f,
                  int g, unsigned h, unsigned char i, short j, unsigned short k, unsigned l,
                  unsigned long m, signed char n) {
    return a + b * 2 + c * 3 + d + e + f * 5 + g + h + i * 7 + j * 11 + k * 13 + l + m + n * 17;
}

int main() {
    int minus = -1;
    unsigned one = 1;
    long unsigned int order = 5;
    short int s = 32767;
    unsigned char uc = 255;

    printf("%d %d %d\n", minus < one, minus > one, minus < (long)one);
    printf("%d %d\n", (unsigned char)minus > minus, (unsigned short)minus == 65535);
    printf("%d %d\n", minus < order, sizeof(short) - 3 > 0);
    printf("%u %u %u\n", big, big + big, big * 3);
    printf("%u %u %u %u\n", big / 7, big % 7, big >> 4, big << 4);
    printf("%lu %lu %lu %lu\n", huge / 10, huge % 10, huge >> 60, huge << 4);
    printf("%d %d\n", huge > 1, huge < 0x7fffffffffffffff);
    printf("%u %u %lu\n", -one, ~one, -huge);
    printf("%d %d %d\n", to_uchar(-1), to_ushort(-1), to_short(40000));
    printf("%u %ld\n", to_uint(-1), (long)to_uint(-1));
    printf("%d %d %d %d\n", bytes[0], bytes[1] + bytes[2], words[0], words[1] << 1);
    printf("%d %d %d\n", shorts[0], shorts[1], shorts[2]);
    printf("%ld %lu %d %d\n", folded, top, sc, text[3]);
    s++; uc++; one -= 2;
    printf("%d %d %u\n", s, uc, one);
    uc -= 1; s /= 2; order *= 3000000000;
    printf("%d %d %lu\n", uc--, s, order);
    printf("%ld %ld\n", minus ? minus : (long)one, (long)(minus ? minus : one));
    unsigned short *p = words;
    p++;
    printf("%d %d\n", *p, (int)(p - words));
    unsigned count = 0;
    for (unsigned i = 3; i < 4; i--) count += i;
    printf("%u %d\n", count, strlen("abc") - 4 > 0);
    printf("%lu\n", sum(255, -2, 65535, 4000000000u, -5, -6, -7, 0xffffffff, 200, -300, 60000,
                        3000000000, 0x8000000000000000, -128));
    printf("%lu %lu %ld\n", 4294967296, 0xffffffffffffffff, 2147483648);
    return to_uchar(511) - 250;
}
