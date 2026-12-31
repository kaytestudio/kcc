#include <stdio.h>
/* More arguments than fit in registers on either CPU, of mixed sizes. */
int many(unsigned char a, short b, unsigned short c, unsigned d, int e, int f, int g, int h, char i, int j, char k, long l, unsigned char m, unsigned short n, short o, unsigned p, signed char q, unsigned long r) {
    printf("%d %d %d %d %d %d %d %d %d %d %d %ld\n", a, b, c, d, e, f, g, h, i, j, k, l);
    printf("%d %d %d %u %d %lu\n", m, n, o, p, q, r);
    return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8 + i * 9 + j * 10 + k * 11 + (int)l;
}
int many_extern(unsigned char a, short b, unsigned short c, unsigned d, int e, int f, int g, int h, char i, int j, char k, long l, unsigned char m, unsigned short n, short o, unsigned p, signed char q, unsigned long r);
int main(void) {
    char buffer[100];
    int n = many(1, -2, 3, -4, 5, -6, 7, -8, 9, -10, 11, 1234567, 200, 65535, -32768, 4000000000u, -128, 0xfedcba9876543210);
    printf("%d\n", n);
    snprintf(buffer, 100, "%d-%s-%c-%d-%d-%d-%d", 1, "two", '3', 4, 5, 6, 7);
    puts(buffer);
    printf("%d %d %d\n", many(n % 7, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 200, 65535, -32768, 4000000000u, -128, 0xfedcba9876543210), 5, many(0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 200, 65535, -32768, 4000000000u, -128, 0xfedcba9876543210));
#ifdef KCC_TEST_HELPER
    printf("%d\n", many_extern(1, -2, 3, -4, 5, -6, 7, -8, 9, -10, 11, 1234567, 200, 65535, -32768, 4000000000u, -128, 0xfedcba9876543210));
#endif
    return 0;
}
