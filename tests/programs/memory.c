#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int counter = 3;
int table[5] = {1, 2, 1 + 2};
char *names[3] = {"one", "two", "three"};
char greeting[] = "hi \"there\"";
static long total;
const char *title = "ti" "tle";
void swap(int *a, int *b) { int t = *a; *a = *b; *b = t; }
int length(const char *s) { const char *p = s; while (*p) p++; return p - s; }
int sum(int values[], int n) { int s = 0; while (n--) s += values[n]; return s; }
int main() {
    int local[6] = {5, 4};
    char text[8] = "abc";
    char exact[3] = "xyz";
    int big[3000];
    int x = 1, y = 2;
    swap(&x, &y);
    printf("%d %d %d\n", x, y, length("hello\tworld\\"));
    printf("%d %d %d %d\n", local[0], local[1], local[5], sum(table, 5));
    printf("%s %s %s %c%c\n", names[0], names[2], greeting, exact[0], exact[2]);
    for (int i = 0; i < 3000; i++) big[i] = i;
    printf("%d %d %d\n", big[0], big[2999], sum(big, 3000));
    int *p = local;
    *p++ = 10; *p = 20; p[2] += 30; ++*p; --p[2];
    printf("%d %d %d %d %d\n", local[0], local[1], local[3], *p, (int)(p - local));
    p = &local[4]; p -= 2;
    printf("%d %d %d\n", (int)(p - local), p == &local[2], p < &local[3]);
    int *heap = (int *)malloc(4 * sizeof(int));
    for (int i = 0; i < 4; i++) heap[i] = i * i;
    int **pp = &heap;
    printf("%d %d\n", (*pp)[3], *(*pp + 2));
    free(heap);
    text[1]++; text[3] = '!'; text[4] = 0;
    int k = 2; int old = k++ + k--;
    char wrap = 127; int before = wrap++;
    printf("%s %d %d %d %d %d\n", text, (int)strlen(text), k, old, before, wrap);
    total = counter++ + ++counter;
    printf("%d %ld %s %s\n", counter, total, title, strchr("find me", 'm'));
    printf("esc: \x41 \101 100%% \\ \?\n");
    return 0;
}
