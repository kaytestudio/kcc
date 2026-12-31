// The size of a variable is a constant, also while its scope is being read
#include <stdio.h>
struct item { char name[12]; struct { long a, b[3]; } inner; struct item *next; };
static char path[40];
extern int later[];
int later[6];
extern int later[];
struct item items[3];
char copy[sizeof path], names[sizeof items[0].name * 2], last[sizeof(items) / sizeof(items[0])];
double rows[2][5];
_Static_assert(sizeof later == 24, "later");
_Static_assert(sizeof items->inner.b == 24, "member");
int open[] = {1, 2, 3};
typedef short thing;

static int inside(char path[99], struct item *item, double (*row)[5]) {
    char pointer[sizeof path], b[sizeof item->inner.b[0]], c[sizeof *item], d[sizeof row[0]], e[sizeof *row];
    int thing[sizeof(thing)];
    {
        long path[3];
        char f[sizeof path];
        printf("%d ", (int)sizeof f);
    }
    char g[sizeof path], h[sizeof thing];
    for (int path = 0; path < 1; path++) { char i[sizeof path]; printf("%d ", (int)sizeof i); }
    switch (24) { case sizeof later: printf("case "); }
    return sizeof pointer + 100 * sizeof b + 1000 * sizeof c + 100000 * sizeof d + 10000000 * sizeof e + sizeof g + sizeof h;
}

int main() {
    char sp[sizeof path], row[sizeof rows[1]], one[sizeof rows[1][2]];
    printf("%d %d %d %d ", (int)sizeof sp, (int)sizeof copy, (int)sizeof names, (int)sizeof last);
    printf("%d %d %d %d ", (int)sizeof row, (int)sizeof one, (int)sizeof open, (int)(sizeof open / sizeof *open));
    printf("%d\n", inside(path, items, rows));
    return 0;
}
