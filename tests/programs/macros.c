// Macros with parameters
#include <stdio.h>

#define SQUARE(x) ((x) * (x))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define NONE() 42
#define EMPTY(x)
#define SPACED (x) + 1
#define NAME(x) #x
#define NAME_OF(x) NAME(x)
#define JOIN(a, b) a##b
#define JOIN_OF(a, b) JOIN(a, b)
#define PRINT(...) printf(__VA_ARGS__)
#define LOG(format, ...) printf("[" format "]\n", ##__VA_ARGS__)
#define COUNT(...) (int)(sizeof((int[]){__VA_ARGS__}) / sizeof(int))
#define NEGATIVE(x) -x
#define MINUS -1
#define REG(n) (*(volatile unsigned char *)(memory + 1 + (n) * 2))
#define SWAP(type, a, b) do { \
        type swapped = a;     \
        a = b;                \
        b = swapped;          \
    } while (0)
#define ALIAS SQUARE
#define SELF(x) (x ? SELF2(x) : 0)
#define SELF2(x) SELF(x)
#define twice(x) twice(x) + 1
#define CALL(f, x) f(x)
#define DEFINE(name, value) static int name(void) { return value; }
#define AT_LEAST(major, minor) (3 > (major) || 3 == (major) && 4 >= (minor))
#define LIST(X) X(red) X(green) X(blue)
#define ENUM(x) color_##x,
#define TEXT(x) #x " "

static unsigned char memory[16];
static int (twice)(int x) { return x * 2; }
static int (SELF)(int x) { return x + 100; }
DEFINE(seven, 7)
DEFINE(
    eight,
    (4 +
     4)
)
enum { LIST(ENUM) COLORS };
#if AT_LEAST(3, 2) && !AT_LEAST(3, 5) && MAX(1, 2) == 2
static int version = 1;
#else
static int version = 0;
#endif
#if 1 + 2 * 3 == 7 && (1 << 4 | 3) == 19 && 10 / 3 % 2 == 1 && ~0 == -1 && 6 - 2 - 1 == 3 && (5 & 6 ^ 1) == 5
#define SUMS 1
#endif
#if defined(MISSING) && 8 / MISSING || 0 ? 1 : 2 > 1 ? SUMS : 0
#define CHOSEN SUMS + 1
#endif
#define LATE(x) (x + LATER)
#define LATER 5
#undef SPACED
#define SPACED(x) [x]
#ifdef SQUARE
#undef EMPTY
#endif

int main(void) {
    int x = 3, y = 4, SQUARE = 9;
    int list[3] = {10, 20, 30};
    printf("%d %d %d %d %d\n", SQUARE(x + 1), MAX(x, y), MAX(SQUARE(x), MAX(y, 2)), NONE(), NONE( ));
    printf("%s|%s|%s|%s\n", NAME(a + b), NAME("a\n" 'b' "\\"), NAME(NONE()), NAME_OF(NONE()));
    printf("%s|%s\n", NAME(  a   +
        b  ), NAME());
    printf("%d %d %d\n", JOIN(x, ), JOIN(1, 2), JOIN_OF(1, JOIN(2, 3)) );
    PRINT("%d, %d\n", x, y);
    PRINT("no arguments\n");
    LOG("plain");
    LOG("%d", x);
    LOG("%d %s", x, "a, (b");
    printf("%d %d\n", COUNT(1, 2, 3), COUNT((1, 2), 3));
    printf("%d %d %d\n", NEGATIVE(-x), NEGATIVE(MINUS), x -MINUS);
    REG(2) = 77;
    printf("%d %d\n", memory[5], REG(1 + 1));
    SWAP(int, x, y);
    if (x > y) SWAP(int, x, y); else SWAP(int, list[0], list[1]);
    printf("%d %d %d %d\n", x, y, ALIAS(5), SQUARE);
    printf("%d %d %d\n", SELF(5), twice(6), CALL(twice, twice(1)));
    printf("%d %d %d %d\n", seven(), eight(), version, LATE(1) + CHOSEN);
    printf("%d %d %d %d " LIST(TEXT) "\n", color_red, color_green, color_blue, COLORS);
    printf("%d %d\n", list SPACED(1), MAX
           (x, 1));
    printf("%d %d %d\n", MAX(1,
                             2), __LINE__ - __LINE__, SQUARE);
    printf("%.1f %d\n", 1.5e1f, MAX(list[1], (x, y)));
    return 0;
}
