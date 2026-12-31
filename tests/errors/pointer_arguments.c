int f(int a) { return a; } int main() { int (*p)(int) = f; return p(1, 2); }
