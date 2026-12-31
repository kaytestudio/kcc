// _Bool, and what <stdbool.h> names bool, true and false
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>

struct flags { bool a; int n; bool b; };

static bool global = 2 > 1, zero, big = 256, table[3] = {5, 0, -1};
static struct flags flags = {true, 7, 0x100};

static bool from_int(int x) { return x; }
static bool from_unsigned(unsigned long x) { return x; }
static bool from_pointer(const void *p) { return p; }
static int sum(bool a, bool b, char c, bool d) { return a + b * 10 + c * 100 + d * 1000; }
static int count(int n, ...) {
    va_list list;
    int total = 0;
    va_start(list, n);
    while (n--) total += (bool)va_arg(list, int);
    va_end(list);
    return total;
}
static bool both(const bool *p, bool (*test)(int)) { return *p && test(256); }

enum { FOLDED = (bool)512 + (_Bool)0 };
_Static_assert(sizeof(bool) == 1 && sizeof(_Bool) == 1 && true && !false, "bool");

int main(void) {
    bool b = 256;
    int x = 0x100;
    unsigned char c = 0x100 >> 1;
    printf("%d %d %d %d %d %d\n", global, zero, big, table[0], table[1], table[2]);
    printf("%d %d %d %d\n", flags.a, flags.b, flags.n, (int)sizeof(flags));
    printf("%d %d %d %d\n", b, from_int(x), from_int(0), from_int(-256));
    printf("%d %d %d\n", from_unsigned(1UL << 31), from_pointer(&x), from_pointer(NULL));
    b = x; b += 5; printf("%d ", b);
    b--; printf("%d ", b);
    b++; b++; printf("%d ", b);
    b ^= 1; printf("%d ", b);
    b |= 0x800; printf("%d ", b);
    b &= 2; printf("%d ", b);
    b = c; b <<= 9; printf("%d\n", b);
    x = b++; printf("%d %d\n", x, b);
    x = 0x100;
    printf("%d %d %d\n", sum(2, 0x300, 1, &x), count(4, 1, 0, 256, -1), both(&global, from_int));
    printf("%d %d %d %d\n", !b, b == true, b ? 3 : 4, -b);
    printf("%d %d %d\n", (bool)x + (bool)c, FOLDED, (int)(bool)(char)x);
    flags.b = flags.n; flags.a = !flags.a;
    printf("%d %d %d\n", flags.a, flags.b, flags.n);
    bool list[] = {x, 0, c, false};
    for (int i = 0; i < 4; i++) printf("%d", list[i]);
    struct flags copy = {x, x, x > 256};
    printf(" %d %d %d\n", copy.a, copy.n, copy.b);
#ifndef __sh__
    double tiny = 0.25, none = -0.0;
    float half = 0.5f;
    b = tiny;
    printf("%d %d %d %d %d\n", b, (bool)none, (bool)half, (bool)0.5, (bool)-0.0f);
    printf("%.1f %d\n", b + tiny, (bool)(tiny - tiny));
#endif
    return 0;
}
