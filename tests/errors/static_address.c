int x; int f(void) { int x = 1; static int *p = &x; return *p; }
