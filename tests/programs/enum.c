// Enum types and constants
int printf(const char *format, ...);

enum color { RED, GREEN = 5, BLUE, NONE = -1, LAST = BLUE * 2 + 1, };
enum plain { ZERO, ONE, TWO };
typedef enum { SMALL = 'a', MASK = 1 << 4 | 1, SAME = SMALL } kind_t;
enum { SIZE = 4, HUGE_ONE = 0xFFFFFFFF };
enum wide { FAR = 0x1234567890, NEXT, NEAR = 3 };
enum low { LOW = -5000000000, HIGH = 1 };
enum top { TOP = 0x7fffffffffffffff, OVER = 0x8000000000000000 };
enum __attribute__((packed)) tiny { T0, T1 = 200 };
typedef enum { S0 = -100, S1 = 100 } __attribute__((packed)) signed_tiny;
enum { MID = 300, MID2 } __attribute__((packed)) mid = MID2;

struct item { enum color color; kind_t kind; enum { IN_A = 7, IN_B } inner; enum tiny tiny; };
int table[SIZE] = {[TWO] = BLUE, [ZERO] = NONE};
char text[LAST];
enum color shade = GREEN;
struct item items[] = {{BLUE, SMALL, IN_B, T1}, {.inner = IN_A, .color = NONE}};

enum color next(enum color c) { return c == RED ? GREEN : c + 1; }
int below(enum plain p) { return p - 1 < 0; }       // enum plain is unsigned
int below_color(enum color c) { return c - 1 < 0; }  // enum color is signed
int hidden(int RED) { int GREEN = RED * 2; { enum { GREEN = 40, OTHER }; RED += GREEN + OTHER; } return RED + GREEN; }

int main(void) {
    printf("%d %d %d %d %d\n", RED, GREEN, BLUE, NONE, LAST);
    printf("%d %d %d %u\n", SMALL, MASK, SAME, HUGE_ONE);
    printf("%ld %ld %ld %ld %d %lu %lu\n", (long)FAR, (long)NEXT, (long)LOW, (long)HIGH, NEAR, (long)TOP, (unsigned long)OVER);
    printf("%d %d %d %d %d %d %d\n", (int)sizeof(enum color), (int)sizeof(enum wide), (int)sizeof(enum low),
           (int)sizeof(enum tiny), (int)sizeof(signed_tiny), (int)sizeof(mid), (int)sizeof(struct item));
    printf("%d %d %d %d\n", (int)sizeof RED, (int)sizeof FAR, (int)sizeof NEAR, (int)sizeof HUGE_ONE);
    printf("%d %d %d %d %d\n", table[0], table[1], table[2], (int)sizeof text, shade);
    printf("%d %d %d %d %d %d\n", items[0].color, items[0].kind, items[0].inner, items[0].tiny, items[1].color, items[1].inner);
    printf("%d %d %d %d\n", next(RED), next(BLUE), below(ZERO), below_color(RED));
    printf("%d %d %d\n", NONE < 0, HUGE_ONE > 0, -1 < ONE);
    printf("%d %d\n", hidden(3), mid);
    printf("%d %d %d\n", -1 < NEAR, -1 < SIZE, -1 < HIGH);
    enum plain p = TWO, *q = &p;
    signed_tiny s = S0;
    (*q)--;
    enum local { RED = 77 } l = RED;
    for (enum plain i = ZERO; i <= TWO; i++) printf("%d ", i);
    printf("%d %d %d %d\n", p, s, l, RED ? SIZE : 0);
    int *null = ZERO;
    return null == 0 ? GREEN : ONE;
}
