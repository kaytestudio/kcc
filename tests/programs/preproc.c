#include <stdio.h>
#include "inc.h"
#include "inc.h"
#define A 1
#define JOINED 10 + \
    5
#if defined(__APPLE__) && defined(__arm64__) || defined(__aarch64__)
#define CPU "arm64"
#elif defined(__x86_64__)
#define CPU "x86_64"
#else
#error unknown cpu
#endif
#if 0
#if 1
int broken(
#else
nor this
#endif
#elif A == 2
int also broken
#elif !defined(B) && A >= 1
int chosen = 7;
#else
int chosen = 8;
#endif
#undef A
#ifndef A
int undefined_ok = 1;
#endif
int main() {
    printf("%d %d %d %s A\n", FROM_HEADER, twice(BASE), JOINED, CPU);
    printf("%d %d %d\n", chosen, undefined_ok, __LINE__);
    return 0;
}
