// Code that is easy to get wrong when it is shortened: values kept in registers,
// comparisons of half a register, constants, far locals and far jumps.
#include <stdio.h>

typedef unsigned long ulong;
typedef unsigned int uint;

struct wide { char tag; short half; int word; long whole; char tail[3]; };
static struct wide table[5];
static char odd1[5], odd2[5], odd3[5], bytes[16];
static int words[8] = {1, 2, 3, 4, 5, 6, 7, 8};
static int calls;

static int next(void) { return ++calls; }
static int add6(int a, int b, int c, int d, int e, int f) { return a - 2 * b + 3 * c - 4 * d + 5 * e - 6 * f; }
static long twice(long x) { return x * 2; }
static uint low(ulong x) { return x; }
static signed char tiny(int x) { return x; }

static void compare(int a, uint b, long c, ulong d) {
    printf("%d%d%d%d%d%d ", a < 0, a < (int)b, (uint)a < b, a == c, a < c, (ulong)a < d);
    printf("%d%d%d%d%d ", b < 5, b - 1 > b, b == c, b < c, b <= d);
    printf("%d%d%d%d ", a > -5, a >= -4096, b > 4095, b > 4096);
    printf("%d%d%d%d\n", !a, !!b, a && b || !c, (a || b) && (c || !d));
}

// Values that need just more than half a register
static void past_half(int a, uint b, uint c) {
    printf("%d%d%d ", (long)b < (long)c, (long)b < a, (long)b - 1 < (long)c);
    printf("%d%d%d ", (ulong)b + b > 5, (ulong)b + c == 0, (long)a + a < 5);
    printf("%d%d%d ", (ulong)b * 2 < c, (ulong)b << 1 == 0, (long)a - 1 > 5);
    printf("%ld %ld %ld\n", twice(b - 1), twice(b + c), twice(-(long)b));
}

static void constants(long x, uint u) {
    printf("%lx %lx %lx %lx\n", x & 0xff00ff00ff00ff00, x | 0x7ffffffff, x ^ 0x1234567890, x & 0xffff0000ffff0000);
    printf("%lx %lx %lx %lx\n", x + 4095, x + 4096, x + 4097, x - 0x123456789);
    printf("%ld %ld %ld %ld %ld\n", x * 3, x * 8, x * 9, x * -1, x * 10);
    printf("%ld %ld %ld %ld\n", x / 8, x % 8, x / -1, x % 7);
    printf("%u %u %u %d\n", u / 16, u % 16, u * 5, (int)u / 4);
    printf("%lx %lx %x %x\n", x << 63, x >> 63, u >> 31, (int)u >> 31);
    printf("%ld %lx %lx %lx\n", -1L, 0x8000000000000000ul, 0xffffffff00001234ul, 0x12340000ul);
    printf("%d %d %x %x\n", (char)(x + 1) == (char)x, (short)u, (unsigned char)(u - 1), (uint)(u << 4) >> 4);
}

static long far_locals(int n) {
    int near = n;
    char big[5000];
    long middle = n * 2;
    int huge[3000];
    short end = n + 3;
    for (int i = 0; i < 5000; i += 7) big[i] = i + n;
    for (int i = 0; i < 3000; i++) huge[i] = i * near;
    huge[2] = end;
    big[4] = near;
    return big[4900] + huge[2999] + huge[2] + big[4] + middle + end + add6(near, end, middle, huge[1], big[7], next());
}

static int asm_between(int x) {
    int out = 0;
#ifdef __aarch64__
    __asm__ volatile("add %w0, %w1, %w2\n\tmov x9, #-1\n\tmov x10, #-1\n\tmov x19, #-1" :
                     "=r"(out) : "r"(x), "r"(x * 3) : "x9", "x10", "x11", "x12", "x19", "x20", "cc");
#else
    __asm__ volatile("movl %1, %0\n\taddl %2, %0\n\tmovq $-1, %%rbx" : "=&r"(out) : "r"(x), "r"(x * 3) : "rbx", "r10", "r11", "cc");
#endif
    return out;
}

// Calls asm_between, and reports whether it kept x19 and x20, which belong to its caller
int check_kept(int (*function)(int), int x);
static void define_check_kept(void) {
#ifdef __aarch64__
    __asm__("b 1f\n\t.globl _check_kept\n\t.globl check_kept\n_check_kept:\ncheck_kept:\n"
        "\tstp x29, x30, [sp, #-32]!\n\tmov x29, sp\n\tstp x19, x20, [sp, #16]\n"
        "\tmov x9, x0\n\tmov x0, x1\n\tmov x19, #1234\n\tmov x20, #4321\n\tblr x9\n"
        "\tadd x0, x19, x20\n\tldp x19, x20, [sp, #16]\n\tldp x29, x30, [sp], #32\n\tret\n1:");
#else
    __asm__("jmp 1f\n\t.globl _check_kept\n\t.globl check_kept\n_check_kept:\ncheck_kept:\n"
        "\tpushq %rbx\n\tmovq %rdi, %rax\n\tmovl %esi, %edi\n\tmovl $5555, %ebx\n\tcallq *%rax\n"
        "\tmovl %ebx, %eax\n\tpopq %rbx\n\tretq\n1:");
#endif
}

// More values wait at once than there are registers
static long deep(long x, long *p) {
    return x - (x * 2 - (x * 3 - (x * 5 - (x * 6 - (x * 7 - (x * 9 - (x * 10 - (x * 11 - (x * 12 - (x * 13 -
        (x * 14 - (x * 15 - (x * 18 - (x * 19 - (x * 20 - (x * 21 - (x * 22 - ((*p++ = x * 23) + *p++ * --*p))))))))))))))))));
}

static int kept_across_asm(int x) {
    int a = x + 1, sum = 0;
    for (int i = 0; i < 3; i++) sum += a * asm_between(i + x) - (x ^ asm_between(a) * (i + 2));
    return sum;
}

static int volatile_loop(void) {
    volatile int left = 5;
    volatile int *at = &left;
    int turns = 0;
    while (*at) { *at = *at - 1; turns++; }
    left;
    return turns * 10 + left;
}

#define X1 x = x * 7 + (i ^ y); y += x >> 3;
#define X8 X1 X1 X1 X1 X1 X1 X1 X1
#define X64 X8 X8 X8 X8 X8 X8 X8 X8
#define X512 X64 X64 X64 X64 X64 X64 X64 X64
#define X4096 X512 X512 X512 X512 X512 X512 X512 X512

// The jumps over and back in here are too far for a conditional one
static uint far_jumps(uint x, int skip) {
    uint y = 1;
    for (int i = 0; i < 3; i++) {
        if (skip != i) {
            X4096 X4096 X4096 X4096 X4096
        } else if (x > 100) {
            continue;
        }
        x++;
    }
    return x + y;
}

int main(void) {
    int numbers[] = {0, 1, -1, 5, -5, 4095, -4096, 2147483647, -2147483647 - 1};
    for (int i = 0; i < 9; i++) {
        for (int j = 0; j < 9; j++) {
            compare(numbers[i], numbers[j], numbers[j], (long)numbers[i] + numbers[j]);
            past_half(numbers[i], numbers[j], numbers[i]);
        }
        constants(numbers[i], numbers[i]);
        constants((long)numbers[i] << 31 | 77, numbers[i] * 3);
    }
    printf("%ld %ld\n", far_locals(3), far_locals(-20));
    printf("%d %d\n", kept_across_asm(4), kept_across_asm(-9));
    define_check_kept();
    printf("%d\n", check_kept(asm_between, 3));
    long some[] = {4, 5, 6};
    printf("%ld ", deep(3, some));
    printf("%ld %ld %ld\n", some[0], some[1], some[2]);
    printf("%d\n", volatile_loop());

    // Pushed values with calls, conditions and assignments between them
    int i = 2, *p = &words[1];
    words[i + 1] += twice(4) * (i > 1 ? next() : -next()) + (i && next());
    p[i] = p[i - 1] + *p * 3;
    i++;
    p++;
    table[i].word = table[1].whole = twice(i) + (table[2].half = 70000);
    table[4].tail[i - 1] = table[i].word >> 3;
    printf("%d %d %d %ld %d\n", i, (int)(p - words), table[i].word, table[1].whole, table[4].tail[2]);
    for (int k = 0; k < 8; k++) printf("%d ", words[k]);
    printf("%d\n", add6(next(), i * next(), i, add6(1, i, 3, next(), 5, 6), table[2].half, -i));

    // Memory seen as another type may be on any boundary
    for (int k = 0; k < 16; k++) bytes[k] = k * 17;
    printf("%x %x %d\n", *(uint *)&bytes[4], *(unsigned short *)(bytes + 6), bytes[9] + bytes[15]);
    odd1[0] = odd2[1] = odd3[2] = 9;
    printf("%x %x %x\n", *(uint *)odd1, *(uint *)odd2, *(uint *)odd3);
    printf("%u %d %d\n", low(0x1234567890), tiny(200) + 1, tiny(-129));
    printf("%u %u\n", far_jumps(3, 1), far_jumps(300, 0));
    return 0;
}
