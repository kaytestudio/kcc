// Function pointers, arrays of arrays, pointers to arrays and #pragma pack
int printf(const char *format, ...);
void *memcpy(void *to, const void *from, unsigned long size);
int abs(int value);

typedef int (*Operation)(int, int);
typedef int Function(int, int);
typedef int Row[4];
typedef struct { long a, b, c; } Big;
typedef struct { int x; char y; } Small;

static int add(int a, int b) { return a + b; }
static int subtract(int a, int b) { return a - b; }
Function multiply;
int multiply(int a, int b) { return a * b; }
static inline int only_in_table(int a, int b) { return a * 100 + b; }
static inline int only_in_static(int a, int b) { return a * 1000 + b; }

static Operation table[] = {add, &subtract, multiply, only_in_table, 0};
static const struct { const char *name; Operation run; int (*more[2])(int, int); } commands[] = {
    {"add", add, {subtract, multiply}},
    {.name = "none", .run = (Operation)0, .more = {[1] = add}},
    {"cast", (Operation)(void *)multiply},
};

static Operation choose(int which) { return which ? add : subtract; }
static int (*choose_plainly(int which))(int, int) { return which == 2 ? 0 : table[which]; }
int (*(*nested)(int))(int, int) = choose;
static int apply(int operation(int, int), int a, int b) { return operation(a, b); }
static int apply_twice(Function *f, int a) { return f(f(a, a), a); }

static signed char narrow(signed char a, unsigned char b, short c) { return (signed char)(a + b + c); }
static Big make_big(long a, Small s) { Big big = {a, s.x, s.y}; return big; }
static Small make_small(int x) { Small s = {x, (char)(x + 1)}; return s; }
static long many(int a, char b, long c, short d, int e, int f, int g, char h, short i, int j, long k) {
    return a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8 + i * 9 + j * 10 + k * 11;
}
static int count;
static void bump(void) { count++; }
static int next(void) { return ++count; }

static void functions(void) {
    Operation f = add;
    printf("%d %d %d %d\n", f(5, 3), (*f)(5, 3), (**f)(5, 3), (&add)(5, 3));
    f = &multiply;
    printf("%d %d\n", f(5, 3), (add)(5, 3));
    for (int i = 0; table[i]; i++) printf("%d ", table[i](7, 2));
    printf("\n");
    for (int i = 0; i < 3; i++) {
        printf("%s %d %d %d\n", commands[i].name, commands[i].run ? commands[i].run(9, 4) : -1,
               commands[i].more[0] ? commands[i].more[0](9, 4) : -1, commands[i].more[1] != 0);
    }
    printf("%d %d %d\n", choose(1)(4, 3), nested(0)(4, 3), choose_plainly(2) == 0);
    printf("%d %d %d\n", apply(add, 1, 2), apply_twice(multiply, 3), apply(choose_plainly(0), 8, 9));

    signed char (*n)(signed char, unsigned char, short) = narrow;
    printf("%d\n", n(300, 511, 70000));
    Big (*big)(long, Small) = make_big;
    Small (*small)(int) = make_small;
    Big b = big(1L << 40, small(65));
    printf("%ld %ld %ld %d\n", b.a, b.b, b.c, (*small)(3).y);
    long (*m)(int, char, long, short, int, int, int, char, short, int, long) = many;
    printf("%ld\n", m(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11));
    int (*print)(const char *, ...) = printf;
    print("%s %d %ld %c %d %d %d %d %d\n", "variadic", 1, 2L, 'c', 4, 5, 6, 7, 8);
    int (*library)(int) = abs;
    printf("%d\n", library(-12));

    void (*call)(void) = bump;
    call(); (*call)(); count ? bump() : call();
    void *raw = (void *)call;
    ((void (*)(void))raw)();
    Operation *cursor = table, chosen[2][2] = {{add, subtract}, {multiply}};
    cursor++;
    printf("%d %d %d %d\n", count, (*cursor)(10, 4), cursor[1](10, 4), chosen[1][0](3, 3) + (chosen[1][1] == 0));
    int calls[3] = {next(), next(), next()};
    // The function is worked out once, and its arguments can call others
    int which = 0;
    printf("%d %d\n", calls[2], table[which++](table[1](9, 1), add(1, 1)));
    printf("%d\n", which);
    static Operation kept = only_in_static;
    printf("%d %d %d\n", kept(2, 3), (which ? 0 : add) == 0, (which ? add : 0)(1, 1));
    printf("%d %d %d\n", (int)sizeof(f), (int)sizeof(table), (int)sizeof(int (*)(int)));
    printf("%d %d %d\n", f == multiply, f != add, !f);
}

int grid[3][4] = {{1, 2, 3, 4}, {5}, {[2] = 9, 10}};
int flat[2][3] = {1, 2, 3, 4};
short open[][2][2] = {{{1, 2}, {3, 4}}, {{5, 6}}, {{7}, {8}}};
char words[][6] = {"one", "three", {'t', 'w', 'o'}};
const char *names[2][2] = {{"a", "b"}, {"c"}};
int *into = &grid[1][2], *row_start = grid[2];
int (*row_pointer)[4] = &grid[1], (*whole)[3][4] = &grid;
extern int later[][3];
struct Board { char kind; unsigned char cells[2][3]; Row rows[2]; } board = {'k', {{1, 2, 3}, {4, 5, 6}}, {{7}, {8, 9}}};

static int sum_rows(int rows[][4], int n) {
    int total = 0;
    for (int i = 0; i < n; i++) for (int j = 0; j < 4; j++) total += rows[i][j] * (i + 1);
    return total;
}
static int sum_row(int (*row)[4]) { return (*row)[0] + (*row)[3]; }
static Row *second(Row *rows) { return rows + 1; }

static void arrays(void) {
    printf("%d %d %d %d\n", grid[0][3], grid[1][0], grid[2][2], grid[2][3]);
    printf("%d %d %d\n", flat[0][2], flat[1][0], flat[1][2]);
    printf("%d %d %d %d\n", (int)sizeof(open), open[1][0][1], open[2][0][0], open[2][1][0]);
    printf("%s %s %s %d\n", words[0], words[1], words[2], (int)sizeof(words[0]));
    printf("%s %d\n", names[1][0], names[1][1] == 0);
    printf("%d %d %d %d\n", (int)(into - &grid[0][0]), *row_start, (*row_pointer)[0], (*whole)[2][3]);
    printf("%d %d\n", later[1][2], (int)sizeof(later[0]));

    int local[3][4];
    for (int i = 0; i < 12; i++) local[i / 4][i % 4] = i * i;
    Row *p = local;
    printf("%d %d %d\n", sum_rows(local, 3), sum_row(&local[2]), sum_row(second(local)));
    p += 2;
    printf("%d %d %d %d\n", (*p)[1], p[-1][3], (int)(p - local), *(*(local + 1) + 2));
    int (*end)[4] = &local[3];
    int steps = 0;
    for (Row *r = local; r < end; r++) (*r)[0] += steps++;
    printf("%d %d %d\n", local[1][0], local[2][0]++, ++local[2][0]);
    printf("%d %d %d %d\n", (int)sizeof(local), (int)sizeof(*local), (int)sizeof(int[3][5]), (int)sizeof(int (*)[5]));
    printf("%d %d %d\n", (int)((char *)(&local + 1) - (char *)local), (int)((char *)(&local[0] + 1) - (char *)local),
           (int)((char *)(local[0] + 1) - (char *)local));
    printf("%d %d %d %d\n", board.cells[1][2], board.rows[1][1], (int)sizeof(board), board.rows[0][1]);
    struct Board copy = board, *bp = &copy;
    bp->cells[1][0] = 250;
    bp->rows[1][3] = 77;
    printf("%d %d %d\n", bp->cells[1][0] + 10, copy.rows[1][3], board.cells[1][0]);
    long cube[2][3][4] = {[1] = {{0}, {1, 2}, {[3] = -5}}};
    cube[0][2][1] = 1L << 33;
    printf("%ld %ld %ld %ld\n", cube[1][1][1], cube[1][2][3], cube[0][2][1], cube[0][0][0]);
    int (*cast)[2] = (int (*)[2])local;
    printf("%d %d\n", cast[1][0], ((int (*)[4])cast)[1][1]);
    printf("%d\n", ((int[2][2]){{1, 2}, {3, 4}})[1][0]);
    static unsigned char kept[2][2] = {{255}, {1, 2}};
    kept[0][0]++;
    printf("%d %d\n", kept[0][0], kept[1][1]);
}
int later[][3] = {{1, 2, 3}, {4, 5, 6}};

#define PACKED_SHOW(type) printf("%s %d\n", #type, (int)sizeof(type))
struct Normal { char a; long b; short c; int d; };
#pragma pack(push, 1)
struct One { char a; long b; short c; int d; };
struct OneHolds { char a; struct Normal n; short s[3]; };
#pragma pack(2)
struct Two { char a; long b; char c; int d; };
#pragma pack(push)
#pragma pack(4)
struct Four { char a; long b; char c; int d; } __attribute__((aligned(16)));
union FourUnion { char a; long b; char c[13]; };
struct Aligned { char a; int b __attribute__((aligned(8))); };
#pragma pack(pop)
struct TwoAgain { char a; long b; };
#pragma pack()
struct Plain { char a; long b; };
#pragma pack(1)
struct Last { char a; int b; };
#pragma pack(pop)
struct After { char a; long b; };
#pragma once
#pragma unknown thing

static long take(struct One one, struct Two *two, struct Last last) {
    return one.b + one.c + one.d + two->b + two->d + last.b;
}

static void swapped(void) {
    short small = -2;
    unsigned long wide = 0x1122334455667788;
    printf("%x %x %d\n", __builtin_bswap16(0x1234), __builtin_bswap16(small), (int)sizeof(__builtin_bswap16(1)));
    printf("%x %x %lx\n", __builtin_bswap32(0x80000001), __builtin_bswap32(small), (long)__builtin_bswap32(255));
    printf("%lx %lx\n", (unsigned long)__builtin_bswap64(wide), (unsigned long)__builtin_bswap64(small));
}

static void packed(void) {
    printf("%d %d %d %d\n", (int)sizeof(struct Normal), (int)sizeof(struct One), (int)sizeof(struct OneHolds), (int)sizeof(struct Two));
    printf("%d %d %d %d\n", (int)sizeof(struct Four), (int)sizeof(union FourUnion), (int)sizeof(struct Aligned), (int)sizeof(struct TwoAgain));
    printf("%d %d %d\n", (int)sizeof(struct Plain), (int)sizeof(struct Last), (int)sizeof(struct After));
    struct One one = {1, 1L << 35, -2, 70000};
    struct Two two = {1, -5, 3, 4};
    struct Last last = {9, -100};
    long (*f)(struct One, struct Two *, struct Last) = take;
    printf("%ld %ld\n", take(one, &two, last), f(one, &two, last));
    unsigned char raw[15];
    memcpy(raw, &one, sizeof(one));
    int total = 0;
    for (int i = 0; i < 15; i++) total = total * 3 + raw[i];
    printf("%d %d\n", total, (int)((char *)&two.d - (char *)&two));
}

int main() {
    functions();
    arrays();
    packed();
    swapped();
    return 0;
}
