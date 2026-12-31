#include <stdio.h>
int add(int a, int b) { return a + b; }
char narrow(int x) { return x; }
long wide(long a, int b) { return a * b; }
int main() {
    int a = 17, b = -5, c = 2147483647;
    char ch = 200;
    long big = 1000000;
    printf("%d %d %d %d %d\n", a + b, a - b, a * b, a / b, a % b);
    printf("%d %d %d %d\n", b / 2, b % 3, b >> 1, a << 3);
    printf("%d %d %d %d\n", a & 6, a | 8, a ^ 3, ~a);
    printf("%d %d %d\n", c + 0, -c, ch);
    printf("%d %ld\n", narrow(300), wide(big, 5000000));
    big = big * 1000000 + 7;
    printf("%ld %ld %d\n", big, big % 1000, (int)big);
    printf("%d %d %d %d\n", a > b, a < b, a == 17, a != 17);
    printf("%d %d %d\n", a >= 17, a <= 16, !a);
    printf("%d %d\n", 1 + 2 * 3 - 4 / 2, (1 + 2) * (3 - 4) / 2);
    printf("%d %d %d\n", 0x1F, 010, 'A' + '\n');
    printf("%d %d\n", 1 | 2 ^ 3 & 4, 1 << 2 + 1);
    printf("%d %d %d\n", (char)511, (int)sizeof(long), (int)sizeof(char *));
    int q = 5; q += 3; q *= 2; q -= 1; q /= 4; q %= 2;
    printf("%d %d\n", q, add(add(1, 2), add(3, add(4, 5))));
    return a + b;
}
