// Structs and unions: layout, members, copies, initializers and calls
int printf(const char *format, ...);

struct point { int x, y; };
typedef struct { char tag; short s; long big; unsigned char bytes[5]; } Mixed;
struct __attribute__((packed)) wire { unsigned char kind; unsigned int length; unsigned short port; };
struct node { int value; struct node *next; };
struct line { struct point from, to; const char *name; };
union word { unsigned int all; unsigned char bytes[4]; struct { unsigned short low, high; }; };
struct outer {
    int kind;
    union { int number; char letter; };
    struct { int a; struct point deep; } inner;
    int list[3];
    int (*callback)(int);
};
struct odd { char c[3]; };
struct seven { char c[7]; };
struct pair { long a, b; };
struct large { long v[5]; int tail; };
struct aligned { char c; int x __attribute__((aligned(16))); } __attribute__((aligned(32)));
typedef struct handle handle_t;
struct handle { int id; handle_t *owner; };

struct point origin = {1, 2};
struct line edges[] = {{{1, 2}, {3, 4}, "first"}, {.name = "second", .to = {.y = 9}}, {5, 6, 7, 8, "flat"}};
Mixed mixed = {'m', -3, 1234567890123L, "abc"};
union word word = {0x01020304};
union word halves = {.bytes = {1, 2, 3, 4}};
struct wire wire = {1, 0xAABBCCDD, 443};
int sparse[8] = {[2] = 5, 6, [6] = 1, [0] = 9};
struct node last = {3, 0};
struct node first = {1, &last};
int *third = &edges[0].to.x;
int *middle = sparse + 3;
struct point grid[4] = {[1] = {3, 4}, [3] = {7}};
char names[sizeof(struct point) + 2] = "hello";
struct aligned lined __attribute__((aligned(64)));
struct large blank;
struct line again = {.to = {1, 2}, .name = "old", .to = {.y = 4}, .name = "new"};
int over[] = {1, 2, 3, [1] = 8, 9, [0] = 7};

struct point add(struct point a, struct point b) {
    struct point r = {a.x + b.x, a.y + b.y};
    return r;
}
struct odd make_odd(char a) { return (struct odd){{a, a + 1, a + 2}}; }
struct seven turn(struct seven s) { char t = s.c[0]; s.c[0] = s.c[6]; s.c[6] = t; return s; }
struct __attribute__((packed)) mess { char c; struct pair p; struct { short s; int n[2]; long *q; } in; };
long untangle(struct mess *m) {
    struct pair p = m->p;
    m->p = (struct pair){p.b, p.a};
    m->in.n[1] += 5;
    *m->in.q = m->in.n[1]++;
    return p.a * 100 + m->p.a + m->in.s;
}
struct pair swap(struct pair p) { struct pair r; r.a = p.b; r.b = p.a; return r; }
struct large grow(struct large in, int by) {
    for (int i = 0; i < 5; i++) in.v[i] += by;
    in.tail = by;
    return in;
}
int mixed_up(int a, struct pair p, struct large l, struct point q, struct odd o, struct pair r, int z) {
    return a + p.a * 2 + p.b * 3 + l.v[4] * 4 + l.tail + q.x * 5 + q.y * 6 + o.c[2] * 7 + r.a * 8 + r.b * 9 + z * 10;
}
struct wire pack(struct wire w) { w.port++; return w; }
int length(struct node *n) { int i = 0; while (n) { i++; n = n->next; } return i; }
void move(struct point *p, int by) { p->x += by; p->y -= by; (*p).x++; }
struct point *pick(struct point *p, int i) { return &p[i]; }

int main(void) {
    printf("%d %d %d %d %d\n", (int)sizeof(struct point), (int)sizeof(Mixed), (int)sizeof(struct wire),
           (int)sizeof(struct outer), (int)sizeof(struct aligned));
    printf("%d %d %d\n", (int)sizeof edges, (int)sizeof(edges[0].name), (int)(sizeof(sparse) / sizeof(sparse[0])));
    printf("%d %d\n", origin.x, origin.y);
    for (int i = 0; i < 3; i++) {
        struct line *e = &edges[i];
        printf("%d %d %d %d %s\n", e->from.x, e->from.y, e->to.x, e->to.y, e->name ? e->name : "none");
    }
    printf("%c %d %ld %s\n", mixed.tag, mixed.s, mixed.big, (char *)mixed.bytes);
    printf("%x %x %x %x\n", word.bytes[0], word.high, word.low, halves.all);
    printf("%u %x %u\n", wire.kind, wire.length, wire.port);
    for (int i = 0; i < 8; i++) printf("%d ", sparse[i]);
    printf("%d %d %d\n", *third, *middle, first.next->value);
    printf("%d %d %d %s\n", grid[1].y, grid[2].x, grid[3].x, names);
    printf("%d %d\n", (int)((unsigned long)&lined % 64), blank.tail);

    int local[4] = {1, 2, 3, 4, [2] = 5};
    printf("%d %d %s %d %d %d %d %d\n", again.to.x, again.to.y, again.name, over[0], over[1], over[2],
           (int)sizeof(over), local[2]);

    struct point a = {3}, b = a, *p = &a;
    b.y = 7;
    a = b;
    a.x++;
    p->y *= 2;
    move(p, 5);
    printf("%d %d %d %d\n", a.x, a.y, b.x, b.y);
    b = add(a, (struct point){10, .y = 20});
    printf("%d %d %d\n", b.x, b.y, add(a, b).y);
    struct point c = a.x > 0 ? a : b;
    printf("%d %d\n", c.x, (a = b).y);

    struct outer o = {1, {2}, {3, {4, 5}}, {6, 7}};
    o.letter = 'z';
    o.inner.deep.y -= 9;
    o.list[2]--;
    printf("%d %c %d %d %d %d\n", o.kind, o.letter, o.inner.a, o.inner.deep.y, o.list[1], o.list[2]);
    struct outer copy;
    copy = o;
    copy.list[0]++;
    printf("%d %d %d\n", copy.list[0], o.list[0], (int)sizeof(copy.callback));

    struct odd odd = make_odd('p');
    struct seven seven = turn((struct seven){"abcdefg"});
    printf("%c%c%c %c%c\n", odd.c[0], odd.c[1], odd.c[2], seven.c[0], seven.c[6]);
    struct pair pair = swap((struct pair){1, 2});
    struct large big = {{1, 2, 3, 4, 5}, 6};
    struct large more = grow(big, 100);
    printf("%ld %ld %ld %ld %d\n", pair.a, pair.b, big.v[4], more.v[4], more.tail);
    printf("%d\n", mixed_up(1, pair, more, a, odd, swap(pair), 12));
    printf("%u %x\n", pack(wire).port, pack(wire).length);

    long out = 1;
    struct mess mess = {1, {2, 3}, {-4, {5, 6}, &out}}, *messes = &mess;
    printf("%d %ld %ld %d\n", (int)sizeof(mess), untangle(messes), out, mess.in.n[1]);

    struct point many[6] = {0};
    for (struct point *q = many; q < many + 6; q++) q->x = q - many;
    many[4] = many[2];
    printf("%d %d %d\n", many[4].x, pick(many, 5)->x, (int)(&many[5] - many));
    struct large rows[3];
    printf("%d %d\n", (int)(&rows[2] - rows), (int)((char *)&rows[2] - (char *)rows));
    struct handle owner = {4, 0}, h = {.owner = &owner};
    h.owner->id += 3;
    printf("%d %d %d\n", owner.id, h.owner->id, length(&first));
    int total = 0;
    int *numbers = (int[]){4, 5, 6};
    for (int i = 0; i < 3; i++) total += numbers[i];
    {
        struct point { char only; } inner = {'i'};
        printf("%d %c %d\n", (int)sizeof(struct point), inner.only, total);
    }
    char text[] = "size", exact[4] = {'a', 'b'};
    printf("%d %d %s\n", (int)sizeof text, (int)sizeof(exact), exact);
    return 0;
}
