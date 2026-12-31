// Division, and 64-bit integers (long long) on a CPU with 32-bit registers.
// The .expected file is what clang's code for another big-endian CPU prints.
#include <stdarg.h>
#include <stdint.h>

int printf(const char *format, ...);

typedef long long s64;
typedef unsigned long long u64;

static unsigned hash;
static void add(u64 v) { hash = hash * 31 + (unsigned)(v >> 32); hash = hash * 31 + (unsigned)v; }
static void show(const char *name, u64 v) { printf("%s %08x%08x\n", name, (unsigned)(v >> 32), (unsigned)v); }
static void sum(const char *name) { printf("%s %08x\n", name, hash); hash = 0; }

enum { COUNT = 30 };
static const u64 values[COUNT] = {
    0, 1, 2, 3, 7, 10, 31, 32, 255, 256, 65535, 65536, 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff,
    0x100000000, 0x100000001, 0x1ffffffff, 0x123456789abcdef, 0x7fffffffffffffff, 0x8000000000000000,
    0x8000000000000001, 0xffffffff00000000, 0xffffffff7fffffff, 0xffffffff80000000, 0xfffffffffffffff6,
    0xffffffffffffffff, 1000000007, 0xfedcba9876543210,
};

// T is a local type. The smallest number divided by -1 is not defined.
#define DIVIDES b && ((T)-1 > 0 || b != (T)-1 || a + a != 0)
#define ALL \
    for (int i = 0; i < COUNT; i++) { \
        for (int j = 0; j < COUNT; j++) { \
            T a = (T)values[i], b = (T)values[j]; \
            add(a + b); add(a - b); add(a * b); add(a & b); add(a | b); add(a ^ b); \
            add(a == b); add(a != b); add(a < b); add(a <= b); add(a > b); add(a >= b); \
            add(a && b); add(a || b); add(a ? a : b); \
            int n = (int)(b & (sizeof(T) * 8 - 1)); \
            add(a << n); add(a >> n); \
            if (DIVIDES) { add(a / b); add(a % b); T c = a; c /= b; add(c); c = a; c %= b; add(c); } \
            if (a < b) add(1); else add(2); \
            while (a > b) { add(3); break; } \
        } \
        T a = (T)values[i]; \
        add(-a); add(~a); add(!a); if (a) add(4); \
    }
static void all_int(void) { typedef int T; ALL sum("int"); }
static void all_unsigned(void) { typedef unsigned T; ALL sum("unsigned"); }
static void all_short(void) { typedef short T; ALL sum("short"); }
static void all_uchar(void) { typedef unsigned char T; ALL sum("unsigned char"); }
static void all_s64(void) { typedef s64 T; ALL sum("s64"); }
static void all_u64(void) { typedef u64 T; ALL sum("u64"); }

// The operands have different sizes
static void mixed(void) {
    for (int i = 0; i < COUNT; i++) {
        for (int j = 0; j < COUNT; j++) {
            s64 a = (s64)values[i];
            u64 u = values[i];
            int b = (int)values[j];
            unsigned c = (unsigned)values[j];
            signed char d = (signed char)values[j];
            add(a + b); add(b - a); add(a * c); add(c - u); add(u ^ d); add(d | a); add(a < b); add(c < a); add(u > b); add(d == a);
            add((b & 1 ? a : b)); add((b & 1 ? d : u)); add((s64)b * b); add((u64)c * c); add((s64)b * c);
            if (c) { add(u / c); add(u % c); add(a / c); add(a % (s64)c); }
            if (d && d != -1) { add(a / d); add(d % (a | 1)); }
            s64 e = a; e += b; add(e); e = a; e -= d; add(e); e = a; e *= c; add(e);
            int f = b; f += a; add(f); f = b; f ^= u; add(f); unsigned char g = b; g *= a; add(g);
        }
    }
    sum("mixed");
}

// By constants, which have shorter code for some
#define BY add(a << n); add(a >> n); add(u >> n); a1 = a; a1 <<= n; add(a1); a1 = a; a1 >>= n; add(a1); u1 = u; u1 >>= n; add(u1);
static void constants(void) {
    for (int i = 0; i < COUNT; i++) {
        s64 a = (s64)values[i], a1;
        u64 u = values[i], u1;
        { enum { n = 0 }; BY } { enum { n = 1 }; BY } { enum { n = 2 }; BY } { enum { n = 7 }; BY }
        { enum { n = 8 }; BY } { enum { n = 15 }; BY } { enum { n = 16 }; BY } { enum { n = 17 }; BY }
        { enum { n = 24 }; BY } { enum { n = 30 }; BY } { enum { n = 31 }; BY } { enum { n = 32 }; BY }
        { enum { n = 33 }; BY } { enum { n = 40 }; BY } { enum { n = 47 }; BY } { enum { n = 48 }; BY }
        { enum { n = 55 }; BY } { enum { n = 62 }; BY } { enum { n = 63 }; BY }
        unsigned v = (unsigned)u;
        int s = (int)a;
        unsigned short h = (unsigned short)u;
        add(v / 1); add(v % 1); add(v / 2); add(v % 2); add(v / 4096); add(v % 4096); add(v / 0x80000000u); add(v % 0x80000000u);
        add(s / 2); add(s % 2); add(s / 8); add(s % 8); add(s / -4); add(s / 10); add(s % 10); add(s / 2u); add(s % 16u);
        add(h / 8); add(h % 8); add(h / 10u); v /= 16; add(v); v %= 32; add(v); h /= 4u; add(h);
        add(a / 2); add(a % 8); add(u / 2); add(u % 8); add(a / 1000000007); add(u / 0x100000000); add(u % 0x100000000);
        add(a + 0x100000000); add(a & 0xffffffff); add(a == -1); add(u > 0xffffffff);
    }
    sum("constants");
}

static s64 counter = 0xfffffffe;
static s64 *next(void) { counter += 1; return &counter; }
static void steps(void) {
    s64 v = 0xffffffff, list[4] = {1, -1, 0x500000006}, *p = list;
    show("post++", v++); show("now", v); show("post--", v--); show("now", v); show("++pre", ++v); show("--pre", --v);
    show("once", (*next())++); show("once", *next() += 0x100000000); show("counter", counter);
    show("p++", *p++); show("p++", *p++); show("(*p)++", (*p)++); show("*p", *p); show("last", list[3]);
    s64 index = 2;
    show("list[ll]", list[index]); show("p", *(list + index)); show("p-", *(p - index));
    p = list; p += index; show("p +=", *p); show("a = b = c", v = list[0] = 0x700000008); show("short", (short)(v = 0x12348765));
    char *text = "hello" + (s64)1;
    printf("%s %d\n", text, (int)(&list[3] - list));
}

struct mixed { char c; s64 v; short s; u64 u; };
struct __attribute__((packed)) tight { char c; s64 v; unsigned u; };
struct pair { s64 a, b; };
union halves { u64 whole; unsigned half[2]; unsigned char byte[8]; };
static struct mixed global = {1, -2, 3, 0x400000005};
static s64 table[2][2] = {{1, -1}, {0x123456789}};
static union halves order = {0x0102030405060708};
static const u64 folded = 0xffffffffffffffff / 10 + (3ULL << 40) % 1000003;

static struct pair swap(struct pair p) { return (struct pair){p.b, p.a}; }
static void memory(void) {
    struct tight tight = {1, 0x1122334455667788, 9};
    struct pair pair = swap((struct pair){5, -6});
    show("tight", tight.v); tight.v = -2; tight.v--; show("tight", tight.v); tight.v <<= 4; show("tight", tight.v);
    printf("%d %x %d\n", tight.c, tight.u, (int)sizeof(tight));
    show("global", global.v); show("global", global.u); global.v *= global.u; show("global", global.v);
    printf("%d %d\n", global.c, global.s);
    show("pair", pair.a); show("pair", pair.b); show("swap", swap(pair).b);
    show("table", table[0][1]); show("table", table[1][0]); show("table", table[1][1]); show("folded", folded);
    printf("%x %x %x\n", order.half[0], order.half[1], order.byte[7]);
    printf("%d %d %d\n", (int)sizeof(s64), (int)sizeof(1LL + 1), (int)sizeof(uint64_t));
    unsigned char bytes[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    show("cast", ((union halves *)(bytes + 4))->whole);
}

static s64 many(int a, s64 b, char c, u64 d, short e, s64 f) { return a + b * 2 + c * 3 + d * 5 + e * 7 + f * 11; }
static s64 list(int n, ...) {
    va_list args;
    va_start(args, n);
    s64 total = 0;
    while (n--) { total = total * 3 + va_arg(args, s64); total += va_arg(args, int); }
    va_end(args);
    return total;
}
static u64 factorial(unsigned n) { return n < 2 ? 1 : n * factorial(n - 1); }
static int narrow(u64 v) { return (int)v; }
static void calls(void) {
    s64 (*pointer)(int, s64, char, u64, short, s64) = many;
    show("many", many(1, -2, 3, 0x400000000, -5, 0x600000006)); show("many", pointer(-1, 2, -3, 4, 5, -6));
    show("list", list(3, 0x100000002LL, 3, -4LL, 5, 6LL, -7)); show("factorial", factorial(20));
    show("nested", many(narrow(7), many(1, 2, 3, 4, 5, 6), 1, factorial(5), narrow(factorial(6)), list(1, 2LL, 3)));
    show("in 32", many((s64)1 << 33 | 5, 1 << 5, 0x101, -1, 0x12345, 2));
}

enum big { SMALL, LARGE = 0x500000000, LARGER };
static int choose(s64 v) {
    switch (v) {
        case -1: return 1;
        case 0: return 2;
        case 0x200000000: return 3;
        case 0x7fffffffffffffff: return 4;
        case -0x7fffffffffffffff - 1: return 5;
        case 0xfffffff0 ... 0x10000000f: return 6;
        default: return 7;
    }
}
static int choose_unsigned(u64 v) {
    switch (v) { case 0xffffffffffffffff: return 1; case 0x8000000000000000 ... 0x8000000000000005: return 2; case 5: return 3; }
    return 4;
}
static void choices(void) {
    static const s64 all[] = {-1, 0, 1, 0x200000000, 0x7fffffffffffffff, 0xffffffef, 0xfffffff0, 0xffffffff, 0x10000000f, 0x100000010};
    for (int i = 0; i < 10; i++) printf("%d", choose(all[i]));
    printf("%d ", choose(-0x7fffffffffffffff - 1));
    printf("%d%d%d%d%d\n", choose_unsigned(-1), choose_unsigned(0x8000000000000005), choose_unsigned(0x8000000000000006), choose_unsigned(5), choose_unsigned(0x100000005));
    enum big big = LARGE;
    show("enum", ++big == LARGER ? LARGER : SMALL); printf("%d %d\n", (int)sizeof(enum big), (int)sizeof(LARGE));
    for (s64 i = 0xfffffffe; i < 0x100000002; i++) printf("%x ", (unsigned)(i >> 4));
    int n = 0;
    for (u64 i = 0x300000000; i; i >>= 1) n++;
    do n++; while (n < 40 && (s64)n << 32);
    printf("%d\n", n);
}

static void builtins(void) {
    for (int i = 1; i < COUNT; i++) { add(__builtin_ctzll(values[i])); add(__builtin_clzll(values[i])); add(__builtin_bswap64(values[i])); }
    sum("builtins");
}

int main(void) {
    all_int(); all_unsigned(); all_short(); all_uchar(); all_s64(); all_u64();
    mixed(); constants(); steps(); memory(); calls(); choices(); builtins();
    return 0;
}
