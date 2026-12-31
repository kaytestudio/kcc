// do, switch, goto, labels and static variables inside functions
int printf(const char *format, ...);

enum kind { NONE, ONE, TWO, LAST = 1000000 };

int classify(int x) {
    switch (x) {
        case 0: return 10;
        case ONE:
        case TWO: x += 100; __attribute__((fallthrough));
        case 7: x++; break;
        default: x = -1; break;
        case -5: { int x = 3; return x; }
        case 'a' ... 'f': return 'A';
        case LAST: return 9;
        case -2147483647 - 1: return 8;
    }
    return x;
}
int wide(long x) {
    switch (x) { case 0x100000001: return 1; case 1: return 2; case -1: return 3; case 5000 ... 0x100000000: return 4; }
    return 0;
}
int narrow(unsigned char c) { switch (c) { case 255: return 1; case -1: return 2; case 300: return 3; } return 0; }
int unsigned_range(unsigned int x) { switch (x) { case 5 ... 0xfffffff0: return 1; case -1: return 2; default: return 0; } }
int unsigned_long(unsigned long x) { switch (x) { case 1 ... 0x8000000000000000: return 1; case -1L: return 2; } return 0; }

// Duff's device: cases inside a loop inside the switch
int copy(char *to, const char *from, int count) {
    int n = (count + 3) / 4;
    switch (count % 4) {
        case 0: do { *to++ = *from++;
        case 3: *to++ = *from++;
        case 2: *to++ = *from++;
        case 1: *to++ = *from++;
                } while (--n > 0);
    }
    return n;
}

int counter(void) {
    static int count = 5, calls;
    static const char *const names[] = {"zero", "one", "two"};
    static struct { int a; char text[6]; } saved = {.text = "saved"};
    static int *address = &count;
    static __attribute__((aligned(64))) char buffer[10];
    calls++;
    saved.a += calls;
    buffer[calls]++;
    (*address)++;
    printf("%s %d %d %s %d %d\n", names[calls % 3], calls, saved.a, saved.text, buffer[1] + buffer[9],
           (int)((unsigned long)buffer % 64));
    return count;
}
int other_counter(int reset) {
    static int count = 1;
    if (reset) { static int count = 70; return count++; }
    { extern int printf(const char *format, ...); int classify(int); count *= classify(0) / 5; }
    return count;
}
static inline int in_line(void) { static int count; return ++count; }
int recursive(int n) { static int depth; if (n == 0) return depth; depth += n; return recursive(n - 1); }

int search(int limit) {
    int i = 0, j, steps = 0;
again:
    for (j = 0; j < limit; j++) {
        steps++;
        if (i * j == 12) goto found;
        switch (j) { case 2: continue; case 5: goto next; }
        steps += 100;
    }
next:
    if (++i < limit) goto again;
    return -1;
found:
    return i * 10000 + j * 1000000 + steps;
}

int main(void) {
    int values[] = {0, 1, 2, 3, 7, -5, 'c', 'g', LAST, -2147483647 - 1};
    for (int i = 0; i < sizeof(values) / sizeof(values[0]); i++) printf("%d ", classify(values[i]));
    printf("\n%d %d %d %d %d\n", wide(0x100000001), wide(1), wide(-1), wide(0x100000000), wide(2));
    printf("%d %d %d %d %d\n", narrow(255), narrow(44), unsigned_range(4), unsigned_range(-20), unsigned_range(-1));
    printf("%d %d %d %d\n", unsigned_long(0), unsigned_long(1), unsigned_long(-1), unsigned_long(-2));
    char text[16] = "";
    int left = copy(text, "hello, world", 11);
    printf("%s %d\n", text, left);
    counter(); counter();
    printf("%d\n", counter());
    printf("%d %d", other_counter(0), other_counter(1));
    printf(" %d %d\n", other_counter(1), other_counter(0));
    in_line();
    printf("%d %d %d %d\n", in_line(), recursive(4), search(5), search(3));

    int i = 0, sum = 0;
    do { if (i == 2) continue; if (i == 5) break; sum += i; } while (i++ < 10);
    do sum++; while (sum < 3);
    do { int i = 1; sum += i; } while (0);
    if (sum) do sum *= 2; while (sum < 50); else sum = 0;
    printf("%d %d\n", i, sum);
    for (i = 0; i < 6; i++) {
        switch (i) { case 1: continue; case 4: break; default: while (1) { sum++; break; } }
        switch (i & 1) case 1: sum += 10;
        switch (i) { }
        switch (i) { sum = 0; default: ; }
    }
    printf("%d\n", sum);
    if (sum > 0) goto end;
    sum = 1;
end: ;
    int after = sum;
    switch (after) { default: { int deep = 2; after += deep; } case 1: after++; }
    printf("%d\n", after);
    goto last;
last:
    return after & 127;
}
