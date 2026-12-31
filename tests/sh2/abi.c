// Calls between kcc's code and the hand-written code in abi.s
#include <stdarg.h>

int printf(const char *format, ...);

struct one { char a; };
struct two { short a; };
struct three { char a, b, c; };
struct eight { int a, b; };
struct bytes { char a[4]; };        // not aligned like a number, so returned in memory
struct twelve { int a, b, c; };

int asm_digits(int a, int b, int c, int d, int e, int f);
int asm_struct(int a, struct twelve b, int c);
int asm_split(int a, int b, int c, struct twelve d);
int asm_small(struct one a, struct three b);
struct eight asm_eight(int a, int b);
struct twelve asm_twelve(int a);
struct bytes asm_bytes(int a);
int asm_calls_c(int (*f)(int, struct twelve, struct one, ...));
int asm_gets_twelve(struct twelve (*f)(int));
long long asm_wide(int a, long long b, long long c);
int asm_calls_wide(long long (*f)(int, long long, int, long long));

// Uses the registers that belong to the caller
static int takes(int a, struct twelve b, struct one c, ...) {
    va_list list;
    int d, e;
    va_start(list, c);
    d = va_arg(list, int);
    e = va_arg(list, int);
    va_end(list);
    __asm__ volatile ("mov #0,r8\n\tmov #0,r13" : : : "r8", "r13");
    return a + b.a * 2 + b.b * 3 + b.c * 4 + c.a * 5 + d * 6 + e * 7;
}

static struct twelve makes(int a) {
    struct twelve result;
    result.a = a;
    result.b = a + 1;
    result.c = a + 2;
    return result;
}

static struct bytes make_bytes(char a) { struct bytes b = {{a, 2, 3, 4}}; return b; }
static struct three make_three(char a) { struct three b = {a, 6, 7}; return b; }
static struct two make_two(short a) { struct two b = {a}; return b; }
static struct one make_one(char a) { struct one b = {a}; return b; }

static long long takes_wide(int a, long long b, int c, long long d) { return a + b * 16 + c * 256 + d * 4096; }

int main(void) {
    long long wide;
    struct twelve t = {0x10, 0x200, 0x3000};
    struct one one = {0x7f};
    struct three three = {1, 2, 3};
    struct eight eight;
    printf("%d\n", asm_digits(1, 2, 3, 4, 5, 6));
    printf("%x\n", asm_struct(1, t, 0x40000));
    printf("%x\n", asm_split(1, 2, 3, t));
    printf("%x\n", asm_small(one, three));
    eight = asm_eight(5, 6);
    printf("%d %d %d\n", eight.a, eight.b, asm_eight(7, 8).a);
    t = asm_twelve(20);
    printf("%d %d %d\n", t.a, t.b, t.c);
    printf("%d\n", asm_calls_c(takes));
    printf("%x\n", asm_gets_twelve(makes));
    printf("%d %d %d %d\n", make_bytes(1).a[0], make_three(5).c, make_two(-300).a, make_one(-9).a);
    printf("%d %d\n", asm_bytes(0x01020304).a[0], asm_bytes(0x01020304).a[3]);
    wide = asm_wide(7, 0x500000001, 0x200000003);
    printf("%x %x\n", (unsigned)(wide >> 32), (unsigned)wide);
    printf("%x\n", asm_calls_wide(takes_wide));
    return 0;
}
