// Inline assembly with operands, the comma operator, functions that take
// "...", and the small features next to them
#include <stdarg.h>
#include <stddef.h>
int printf(const char *format, ...);
int vprintf(const char *format, va_list list);
int vsnprintf(char *text, unsigned long size, const char *format, va_list list);

struct packed { char kind; int value; long wide; } __attribute__((packed));
struct parts { char a; struct { short b; union { int c; long d[3]; }; } inner[4]; int last; };
_Static_assert(sizeof(struct packed) == 13, "packed");
_Static_assert(offsetof(struct parts, last) == 1 * 8 + 4 * 32, "last");
_Static_assert(__builtin_offsetof(struct parts, inner[2].d[1]) == 8 + 64 + 16, "nested");

#ifdef __aarch64__
#define ADD "add %w0, %w1, %w2"
static long pinned(long a, long b) {
    register long x3 asm("x3") = a, x20 __asm__("x20") = b;
    asm volatile("add x3, x3, x20, lsl #1\n\tmov x20, #7" : "+r"(x3), "+r"(x20) : : "memory");
    return x3 * 100 + x20;
}
static long many(long a, long b) {
    long c, d, e;
    asm("mov %[c], %[a]\n\tadd %[d], %[c], %[b]\n\tmul %[e], %[d], %[a]\n\tsub %[a], %[a], #1"
        : [c] "=&r"(c), [d] "=&r"(d), [e] "=&r"(e), [a] "+r"(a) : [b] "r"(b)
        : "x0", "x1", "x2", "x9", "x10", "x19", "x21", "cc", "v0", "memory");
    return a + b * 10 + c * 100 + d * 1000 + e * 10000;
}
static int memory(int *p, int add) {
    int old;
    asm("ldr %w0, %1\n\tadd %w2, %w0, %w2\n\tstr %w2, %1" : "=&r"(old), "+m"(*p), "+r"(add));
    return old;
}
static int constants(int a) {
    asm("add %w0, %w0, %1\n\tadd %w0, %w0, #%c2 // 100%% %x0" : "+r"(a) : "i"(5 * 3), "I"(sizeof(long)));
    return a;
}
static long matched(long a) {
    long b;
    asm("add %0, %0, #1" : "=r"(b) : "0"(a));
    return b;
}
static void nothing(void) { asm volatile("nop" : : : "x0", "x1", "x8", "x30"); asm("// 100%%" ::); }
#else
#define ADD "leal (%q1,%q2), %k0"
static long pinned(long a, long b) {
    register long x3 asm("r10") = a, x20 __asm__("rbx") = b;
    asm volatile("leaq (%%r10,%%rbx,2), %%r10\n\tmovl $7, %%ebx" : "+r"(x3), "+r"(x20) : : "memory");
    return x3 * 100 + x20;
}
static long many(long a, long b) {
    long c, d, e;
    asm("movq %[a], %[c]\n\tleaq (%[c],%[b]), %[d]\n\tmovq %[d], %[e]\n\timulq %[a], %[e]\n\tdecq %[a]"
        : [c] "=&r"(c), [d] "=&r"(d), [e] "=&r"(e), [a] "+r"(a) : [b] "r"(b)
        : "rax", "%rcx", "rdx", "r8", "rbx", "r13", "cc", "xmm0", "memory");
    return a + b * 10 + c * 100 + d * 1000 + e * 10000;
}
static int memory(int *p, int add) {
    int old;
    asm("movl %1, %0\n\taddl %0, %2\n\tmovl %2, %1" : "=&r"(old), "+m"(*p), "+r"(add));
    return old;
}
static int constants(int a) {
    asm("addl %1, %0\n\taddl $%c2, %k0 # 100%%" : "+a"(a) : "i"(5 * 3), "Ir"(sizeof(long)) : "cc");
    return a;
}
static long matched(long a) {
    long b;
    asm("nop\n\tincq %0" : "=d"(b) : "0"(a));
    return b;
}
static void nothing(void) { asm volatile("nop" : : : "rax", "rcx", "r15"); asm("# 100%%" ::); }
#endif

static int side;
static int touch(int by) { return side += by; }
static void assembly(void) {
    int sum;
    asm(ADD : "=r"(sum) : "r"(40), "r"(2));
    printf("%d %ld %ld\n", sum, pinned(5, 6), many(3, 4));
    int numbers[3] = {1, 2, 3}, at = 0;
    printf("%d %d\n", memory(&numbers[1], 40), numbers[1]);
    printf("%d %ld\n", constants(1), matched(-5));
    // The place an output goes to is worked out once, before the assembly
    asm(ADD : "=r"(numbers[at++]) : "r"(numbers[2]), "r"(touch(3)));
    printf("%d %d %d\n", numbers[0], at, side);
    struct packed packed = {1, 2, 3};
    asm(ADD : "=r"(packed.value) : "r"(packed.value), "r"(70000));
    signed char small;
    asm(ADD : "=r"(small) : "r"(100), "r"(100));
    unsigned short *pointer = &(unsigned short){9};
    asm(ADD : "=r"(*pointer) : "r"(*pointer), "r"(65535));
    printf("%d %ld %d %d\n", packed.value, packed.wide, small, *pointer);
    nothing();
}

static void commas(void) {
    int a = 1, b = (a++, a + 1), i, j;
    for (i = 0, j = 10; i < j; i++, j--) a += j;
    for (int x = 0, *y = &a, z[2] = {5}; x < 2; x++) *y += z[x];
    printf("%d %d %d %d\n", a, b, i, j);
    while (a--, a > 90) b++;
    if (b = 3, b == 4) printf("no\n");
    int list[] = {(1, 2), 3};
    printf("%d %d %d\n", list[0], (int)(sizeof list / sizeof list[0]), list[a = 0, 1]);
    struct pair { long x, y, z; } p = {1, 2, 3}, q = {4, 5, 6};
    printf("%ld %d\n", (touch(1), a ? p : q).y, (touch(1), side));
}

struct small { int a, b; };
struct large { long v[3]; };
struct odd { char c[11]; };
struct tight { char c; long l; } __attribute__((packed));

static long sum(int count, ...) {
    va_list list, again;
    long total = 0;
    va_start(list, count);
    va_copy(again, list);
    for (int i = 0; i < count; i++) total = total * 3 + va_arg(list, int);
    va_end(list);
    for (int i = 0; i < count; i++) total += va_arg(again, int);
    va_end(again);
    return total;
}
static void print(const char *format, ...) {
    va_list list;
    __builtin_va_start(list, format);
    vprintf(format, list);
    va_end(list);
}
static long take_two(va_list *list) { return va_arg(*list, long) + va_arg(*list, long); }
static long take_one(va_list list) { return va_arg(list, long); }
struct large mixed(char a, struct small b, struct large c, short d, const char *kinds, ...) {
    struct large out = {{a, b.a + b.b, c.v[1] + d}};
    va_list list;
    va_start(list, kinds);
    for (; *kinds; kinds++) {
        switch (*kinds) {
            case 'i': out.v[0] = out.v[0] * 7 + va_arg(list, int); break;
            case 'u': out.v[0] = out.v[0] * 7 + va_arg(list, unsigned); break;
            case 'l': out.v[1] = out.v[1] * 7 + va_arg(list, long); break;
            case 'p': out.v[1] += *va_arg(list, short *); break;
            case 's': { struct small s = va_arg(list, struct small); out.v[2] = out.v[2] * 7 + s.a - s.b; break; }
            case 'L': out.v[2] = out.v[2] * 7 + va_arg(list, struct large).v[2]; break;
            case 'o': { struct odd o = va_arg(list, struct odd); out.v[2] = out.v[2] * 7 + o.c[10]; break; }
            case 't': out.v[2] = out.v[2] * 7 + va_arg(list, struct tight).l; break;
            case '2': out.v[1] += take_two(&list); break;
        }
    }
    out.v[1] += take_one(list);
    va_end(list);
    return out;
}

static void variadic(void) {
    printf("%ld %ld %ld\n", sum(0), sum(3, 1, -2, 3), sum(12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12));
    print("%s %d %ld %c %u %x %d %d %d %s\n", "nine", -1, 1L << 40, 'c', 3000000000u, 255, 6, 7, 8, "end");
    struct small s = {9, 4};
    struct large l = {{1, 2, 3}}, r;
    struct odd o = {"0123456789"};
    struct tight t = {1, -77};
    short number = -300;
    o.c[10] = 12;
    r = mixed(1, s, l, -5, "iulpsLot2", -4, 4000000000u, 1L << 35, &number, s, l, o, t, 5L, 6L, 1000L);
    printf("%ld %ld %ld\n", r.v[0], r.v[1], r.v[2]);
    r = mixed(1, s, l, -5, "ttssoLLslis2o", t, t, s, s, o, l, l, s, 3L, 8, s, 1L, 2L, o, 9L);
    printf("%ld %ld %ld\n", r.v[0], r.v[1], r.v[2]);
}

typedef void Nothing;
static int none(Nothing) { return 4; }
static int unnamed(int, int b) { return b; }
static int counter;
static void builtins(void) {
    long wide = 5;
    char text = 'a';
    short *where = 0;
    printf("%d %d %d\n", __atomic_fetch_add(&counter, 5, 0), __atomic_fetch_sub(&counter, 7, 4), counter);
    printf("%d %d\n", __atomic_exchange_n(&text, 'z', 3), text);
    __atomic_store_n(&wide, -1L << 40, 3);
    printf("%ld %d\n", __atomic_load_n(&wide, 2), (int)(__atomic_exchange_n(&where, (short *)16, 3) == 0) + (where != 0));
    __sync_synchronize();
    printf("%d %d %d %d %d %d\n", __builtin_ctz(8), __builtin_ctzl(1L << 40), __builtin_ctzll(6), __builtin_clz(1),
           __builtin_clzl(1), __builtin_clzll(1L << 62));
    printf("%d %d %d\n", unnamed(1, 2) + none(), (int)offsetof(struct parts, inner[1].b), (int)offsetof(struct parts, inner[3].c));
}

int main() {
    register int fast = 3;
    _Static_assert(1, "in a function");
    assembly();
    commas();
    variadic();
    builtins();
    return fast;
}
