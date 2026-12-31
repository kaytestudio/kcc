// float and double: literals, arithmetic, conversions, conditions, constants
#include <stdio.h>
#include <math.h>

typedef double real;
typedef struct { double x, y, w, h; } Rect;
struct mixed { char kind; float small; double large; int count; } __attribute__((packed));
union bits { double number; unsigned long whole; float halves[2]; };

double table[] = {1, -2.5, 1e3, .5, 0x1.8p1, 1.f, 3 / 2, 3 / 2.0, -0.0};
float small_table[4] = {0.1, 0.1f, 16777217, [3] = -(1.5f + 2)};
static const real third = 1.0 / 3;
int rounded = 2.99, chosen = 1.5 > 1 ? 7 : 8, sized[(int)3.7];
unsigned long huge = 1.8446744073709549568e19;
struct mixed global = {'g', 1.25, -2.5, 7.9};
Rect corner = {1, 2, .w = 0.5};
double big = 18446744073709551615u, not_zero = !0.5 || 0.1;

static void show(const char *name, double value) {
    union bits bits;
    bits.number = value;
    printf("%s %g %lx\n", name, value, bits.whole);
}

static double e5 = 5;
#define e5f 7
static void literals(void) {
    show("1.e5f", 1.e5f);
    show("0.1f", 0.1f);
    show("0.1", 0.1);
    show("1e-3", 1e-3);
    show("1E+3", 1E+3);
    show("0x.8p-2", 0x.8p-2);
    show("denormal", 4.9e-324);
    show("large", 1.7976931348623157e308);
    show("long", 3.14159265358979323846264338327950288419716939937510582097494459230781640628620899);
    show("e5", e5 + e5f);
    printf("%d %d %d\n", (int)sizeof 1.0, (int)sizeof 1.0f, (int)sizeof(1.0f + 1));
}

static void conversions(double d, float f, int i, unsigned u, long l, unsigned long ul) {
    show("i", i); show("u", u); show("l", l); show("ul", ul);
    show("fi", (float)i); show("fu", (float)u); show("fl", (float)l); show("ful", (float)ul);
    show("f", f); show("d to f", (float)d);
    printf("%d %u %ld %lu\n", (int)d, (unsigned)-d, (long)d, (unsigned long)-d);
    printf("%d %d %d %d\n", (char)f, (short)f, (unsigned char)f, (unsigned short)(f * 100));
    printf("%lu %lu\n", (unsigned long)1e19, (unsigned long)(d * -1e13));
    i = 9.99;
    u = 3e9;
    f = i;
    l = f * 1.5;
    printf("%d %u %g %ld\n", i, u, f, l);
    show("mixed", i / 2 + d / 2 + 'a' + ul);
}

static void operators(double a, double b, float c) {
    show("+", a + b); show("-", a - b); show("*", a * b); show("/", a / b);
    show("c+", c + 0.1f); show("c*", c * a); show("neg", -a); show("-0", -(a - a)); show("+c", +c);
    a += 1; a -= c; a *= 3; a /= 7; show("compound", a);
    c++; --c; c += 0.1; show("float", c);
    show("postfix", a++ + b-- + c--); show("after", a + b + c);
    int i = 10, *p = &i;
    i *= 1.25; i -= 0.5; *p /= 0.3;
    unsigned char small = 200;
    small += 20.9; small++;
    printf("%d %d\n", i, small);
    double values[3] = {a, 1, i}, *at = values;
    *at++ = 8; *at += *(at - 1); at[1] = -*at;
    printf("%g %g %g\n", values[0], values[1], values[2]);
    show("sqrt", sqrt(2)); show("pow", pow(2, 0.5f)); show("fmod", fmod(-7, 3)); show("sqrtf", sqrtf(2));
    show("?:", i ? 1 : 2.5); show("?: f", a > 1e9 ? 1.5f : i); show("comma", (i, c));
}

static void compare(double a, double b) {
    float c = a, d = b;
    printf("%d%d%d%d%d%d ", a == b, a != b, a < b, a <= b, a > b, a >= b);
    printf("%d%d%d%d%d%d ", c == d, c != d, c < d, c <= d, c > d, c >= d);
    printf("%d%d%d%d%d%d ", !a, !!a, a && b, a || b, a ? 1 : 2, c ? 1 : 2);
    int loops = 0;
    if (a) loops += 100;
    while (b) { b = 0; loops++; }
    do loops++; while (c && c++ < 0);
    for (; d; d = 0) loops += 10;
    printf("%d\n", loops);
}

static Rect scale(Rect r, double by) { return (Rect){r.x * by, r.y * by, r.w * by, r.h * by}; }
static float half(float value) { return value / 2; }
static int whole(double value) { return value; }
static double wide(int value) { return value; }

int main() {
    for (int i = 0; i < 9; i++) show("table", table[i]);
    for (int i = 0; i < 4; i++) show("small", small_table[i]);
    show("third", third); show("big", big); show("not_zero", not_zero);
    printf("%d %d %d %lu\n", rounded, chosen, (int)sizeof sized, huge);
    printf("%d %g %g %d %d\n", global.kind, global.small, global.large, global.count, (int)sizeof global);
    literals();
    conversions(-2.75, 97.5f, -7, 4000000000u, -(1L << 62) - 1, 0xfffffffffffffbffu);
    conversions(-1e5, 100.99f, 16777217, 16777217, 16777217, (1ul << 63) + 1025);
    operators(3.5, -0.3, 2.25f);
    double zero = 0, nan = zero / zero;
    compare(1, 2); compare(2, 1); compare(1, 1); compare(zero, -zero); compare(-zero, 5); compare(nan, 1); compare(nan, nan);
    compare(1 / zero, -1 / zero); compare(1e-320, 0);
    global.small += 0.5; global.large *= global.small; global.count = global.large;
    printf("%g %g %d\n", global.small, global.large, global.count);
    Rect r = scale((Rect){1, .y = 2.5, corner.w, 4}, 1.5);
    printf("%g %g %g %g %g\n", r.x, r.y, r.w, r.h, scale(r, 2).h);
    double (*call)(int) = wide;
    printf("%g %d %g %g\n", half(5), whole(7.9f), wide(3.9), call(4) + half(1));
    static double kept = 2.5;
    kept *= kept;
    union bits pair = {.halves = {1.5f, -2}};
    printf("%g %lx %d\n", kept, pair.whole, (int)(0.1 + 0.2 == 0.3));
    return 3.99;
}
