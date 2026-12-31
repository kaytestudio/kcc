// kcc used to report the first member it could not read forever
struct s { long double bad; unsigned int a; int *b; int (*f)(int); struct { short c; } d; int e; };
union u { char *p; long q; };
int main() { return 0; }
