// Structs passed to and returned from functions. run_programs.sh also splits
// this file in two, to link kcc's code with the system compiler's.
int printf(const char *format, ...);

struct byte { unsigned char c; };
struct odd { char c[3]; };
struct point { int x, y; };
struct twelve { int v[3]; };
struct pair { long a, b; };
struct seventeen { char c[17]; };
struct large { long v[5]; int tail; };
struct __attribute__((packed)) wire { unsigned char kind; unsigned int length; unsigned short port; };
union any { long number; unsigned char bytes[8]; };

int registers(struct byte a, struct odd b, struct point c, struct twelve d, struct pair e);
int stack(int a, int b, int c, int d, int e, struct pair f, int g, struct odd h, char i, struct point j, struct pair k, short l);
int copies(struct large a, int b, struct seventeen c, struct wire d, struct large e, union any f, struct wire g);
struct byte return_byte(int a);
struct odd return_odd(int a);
struct twelve return_twelve(int a, struct twelve b);
struct pair return_pair(struct pair a);
struct wire return_wire(struct wire a, int b);
struct seventeen return_seventeen(int a);
struct large return_large(struct large a, int b, int c, int d, int e, int f, int g, int h, int i, struct point j);

#ifndef CALLER_ONLY
int __attribute__((weak)) registers(struct byte a, struct odd b, struct point c, struct twelve d, struct pair e) {
    return a.c + b.c[2] * 3 + c.x * 5 + c.y * 7 + d.v[0] * 11 + d.v[2] * 13 + (int)e.a * 17 + (int)e.b * 19;
}
int stack(int a, int b, int c, int d, int e, struct pair f, int g, struct odd h, char i, struct point j, struct pair k, short l) {
    printf("%d %d %d %d %d %ld %ld %d %d %d %d %d %ld %ld %d\n",
           a, b, c, d, e, f.a, f.b, g, h.c[0], i, j.x, j.y, k.a, k.b, l);
    return h.c[2];
}
int copies(struct large a, int b, struct seventeen c, struct wire d, struct large e, union any f, struct wire g) {
    a.v[0]++;
    e.tail--;
    printf("%ld %ld %d %d %d %u %u %u %ld %d %ld %u\n", a.v[0], a.v[4], a.tail, b, c.c[16], d.kind, d.length,
           d.port, e.v[2], e.tail, f.number, g.port);
    return f.bytes[0];
}
struct byte return_byte(int a) { struct byte r = {a}; return r; }
struct odd return_odd(int a) { struct odd r = {{a, a + 1, a + 2}}; return r; }
struct twelve return_twelve(int a, struct twelve b) { b.v[a] = -a; return b; }
struct pair return_pair(struct pair a) { struct pair r = {a.b, a.a}; return r; }
struct wire return_wire(struct wire a, int b) { a.length += b; a.port = b; return a; }
struct seventeen return_seventeen(int a) { struct seventeen r = {{[16] = a, [0] = a + 1}}; return r; }
struct large return_large(struct large a, int b, int c, int d, int e, int f, int g, int h, int i, struct point j) {
    a.v[1] = b + c + d + e + f + g + h + i;
    a.tail = j.x * j.y;
    return a;
}
#endif

#ifndef HELPER_ONLY
int main(void) {
    struct byte byte = {250};
    struct odd odd = {{1, 2, 3}};
    struct point point = {-4, 5};
    struct twelve twelve = {{6, 7, 8}};
    struct pair pair = {123456789012L, -9};
    struct seventeen seventeen = {"0123456789abcdef"};
    struct large large = {{1, 2, 3, 4, 5}, 6};
    struct wire wire = {200, 4000000000u, 65535};
    union any any = {.bytes = {1, 2, 3}};

    printf("%d\n", registers(byte, odd, point, twelve, pair));
    printf("%d\n", stack(1, 2, 3, 4, 5, pair, 7, odd, 'i', point, (struct pair){10, 11}, -12));
    printf("%d\n", copies(large, 2, seventeen, wire, return_large(large, 1, 2, 3, 4, 5, 6, 7, 8, point), any, wire));
    printf("%ld %d\n", large.v[0], large.tail);
    printf("%d %d %d\n", return_byte(77).c, return_odd(5).c[2], return_twelve(1, twelve).v[1]);
    pair = return_pair(return_pair(return_pair(pair)));
    wire = return_wire(wire, 9);
    seventeen = return_seventeen(42);
    large = return_large(large, 1, 1, 1, 1, 1, 1, 1, 1, (struct point){.y = 3, .x = 4});
    printf("%ld %ld %u %u %d %d %d\n", pair.a, pair.b, wire.length, wire.port, seventeen.c[0], seventeen.c[1],
           seventeen.c[16]);
    printf("%ld %ld %d\n", large.v[1], large.v[4], large.tail);
    return 0;
}
#endif
