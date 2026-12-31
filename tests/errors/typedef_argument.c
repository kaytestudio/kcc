typedef struct { int a; } s; int f(s a) { return a.a; } int main() { return f(1); }
