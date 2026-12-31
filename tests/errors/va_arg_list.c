int f(int a, ...) { return va_arg(a, int); } int main() { return f(1, 2); }
