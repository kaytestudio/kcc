#include <stdio.h>
#define LIMIT 10
int side = 0;
int touch(int value) { side = side + 1; return value; }
int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
int is_odd(int n);
int is_even(int n) { if (n == 0) return 1; return is_odd(n - 1); }
int is_odd(int n) { if (n == 0) return 0; return is_even(n - 1); }
void nothing(void) { return; }
int main() {
    /* comment with "quotes" and ' marks */
    for (int i = 0; i < LIMIT; i++) {
        if (i == 3) continue;
        if (i == 7) break;
        printf("%d ", i); // trailing comment
    }
    int n = 0, i;
    while (1) { if (++n > 4) break; }
    for (i = 10; i; i -= 3) if (i < 0) break;
    printf("%d %d\n", n, i);
    if (touch(0) && touch(1)) printf("no\n"); else printf("side %d\n", side);
    if (touch(1) || touch(1)) printf("side %d\n", side);
    printf("%d %d %d %d\n", 5 && 0, 5 && 6, 0 || 0, 0 || 9);
    printf("%d %d %d\n", fib(15), is_even(10), is_odd(10));
    int x = 1;
    { int x = 2; { int x = 3; printf("%d ", x); } printf("%d ", x); }
    printf("%d\n", x);
    nothing();
    ;
    return n;
}
