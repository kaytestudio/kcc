int f(void) { return 1; } int main() { int (*p)(void) = f; p++; return 0; }
