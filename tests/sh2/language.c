// What is different on a 32-bit big-endian CPU, and its short branches and constants
int printf(const char *format, ...);

struct mixed { char a; short b; char c; int *d; long e; };
struct __attribute__((packed)) tight { char a; int b; short c; char *d; };
struct five { char a[5]; };

static unsigned char bytes[] = {1, 2, 3, 4, 5, 6, 7, 8};
struct tight tight = {1, 0x01020304, -2, (char *)&bytes[2]};
static int *const pointer = (int *)(bytes + 4);
static struct five fives[8];
int kept __attribute__((section(".kept"))) = 77;
extern int missing __attribute__((weak));
enum { TOP = 0x80000000, LAST = 0x7fffffff };

int factor = 7;

static unsigned rotate(unsigned x, int by) { return x << by | x >> (32 - by); }
static int shift(int x, int by) { return x >> by; }

static int constant_shifts(int x) {
    unsigned u = x;
    return (x >> 1) ^ (x >> 5) ^ (x >> 7) ^ (x >> 8) ^ (x >> 16) ^ (x >> 19) ^ (x >> 27) ^ (x >> 31) ^
           (u >> 1) ^ (u >> 11) ^ (u >> 23) ^ (u >> 31) ^ (x << 3) ^ (x << 13) ^ (x << 31);
}

static int choose(int x) {
    switch (x) {
        case -1000000: return 1;
        case -1: return 2;
        case 0: return 3;
        case 100 ... 200: return 4;
        default: return 6;
    }
}

#define STEP x = x * 31 + (x >> 3) + 100000; if (x & 0x10000) total += x & 0x7777; else total ^= x;
#define STEPS STEP STEP STEP STEP STEP STEP STEP STEP
#define MANY STEPS STEPS STEPS STEPS STEPS STEPS STEPS STEPS

// Long enough that neither the constants nor any kind of branch reaches across it
static int far(int x, int stop) {
    int total = 0;
    for (int i = 0; i < 3; i++) {
        if (i == stop) goto out;
        if (total == 12345) continue;
        MANY
        MANY
    }
    total++;
out:
    return total;
}

// Not as long, so that only some kinds of branch reach
static int near(int x, int skip) {
    int total = 0;
    if (skip) {
        STEPS
        STEPS
    }
    return total + x;
}

#define ADD x += 123456; x ^= 0x7654321; x += factor;
#define ADDS ADD ADD ADD ADD ADD ADD ADD ADD
#define STRAIGHT ADDS ADDS ADDS ADDS

// With no jump that the constants could go behind
static int straight(int x) { STRAIGHT STRAIGHT return x; }

static int last;

static void change(void) { last = tight.b; }

// Storing where nothing is aligned uses the same register as calls and long jumps
static int stores(int x) {
    int total = 0;
    if (x > 5) {
        tight.b = x * 3;
        goto out;
    }
    tight.b = x * 7;
    change();
    total = last;
    MANY
    MANY
    tight.b = x;
out:
    change();
    return last + total;
}

static int operands(int a, int b) {
    int sum, low;
    short half = 5;
    register int fixed __asm__("r9") = a;
    __asm__ ("mov %1,%0\n\tadd %2,%0" : "=&r" (sum) : "r" (a), "r" (b));
    __asm__ ("add %1,%0" : "+r" (sum) : "I" (100));
    __asm__ ("mov.w %1,%0" : "=r" (low) : "m" (half));
    __asm__ ("and #15,%0" : "+z" (low));
    __asm__ ("add #1,%0" : "+r" (fixed));
    return sum * 100 + low * 10 + fixed;
}

int main(void) {
    int many[100], i = 5, *p = many;
    struct five *f = &fives[7];
    unsigned one = 1;
    long negative = -1;
    printf("%d %d %d %d\n", (int)sizeof(long), (int)sizeof(void *), (int)sizeof(struct mixed), (int)sizeof(struct tight));
    printf("%d%d%d%d %x %x\n", *(char *)&one, ((char *)&one)[1], ((char *)&one)[2], ((char *)&one)[3], *pointer, *(short *)bytes);
    printf("%x %d %x\n", tight.b, tight.c, *tight.d);
    tight.b = -5; tight.b += 3; tight.c++;
    printf("%d %d %d\n", tight.a, tight.b, tight.c);
    printf("%d %d %d\n", negative < one, (char)200, (unsigned)TOP > LAST);
    printf("%d %d\n", (int)(f - fives), &missing == 0);
    for (i = 0; i < 100; i++) *p++ = i * factor;
    printf("%d %d %d\n", many[99], (int)(p - many), kept);
    printf("%x %x %d %d\n", rotate(0x12345678, 8), rotate(0x80000001u, 31), shift(-1000, 3), shift(-1, 31));
    printf("%x %x\n", constant_shifts(0x7654321), constant_shifts(-0x7654321));
    printf("%d%d%d%d%d\n", choose(-1000000), choose(-1), choose(0), choose(150), choose(7));
    printf("%d %d\n", far(3, 9), far(-3, 1));
    printf("%x %x %d %d\n", __builtin_bswap32(0x11223344), __builtin_bswap16(0x1122), __builtin_ctz(40), __builtin_clz(40));
    printf("%d %d %d\n", near(3, 1), near(3, 0), straight(5));
    printf("%d %d\n", stores(100), stores(3));
    bytes[1] = 200;
    printf("%d %d\n", bytes[1], ((unsigned short *)bytes)[0] < 0x1000);
    printf("%d\n", operands(3, 4));
    printf("%d %d %d\n", 100 / 7, -100 % 7, (int)(sizeof(many) / sizeof(many[0])));
    return i;
}
