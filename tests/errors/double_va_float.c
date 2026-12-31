int f(int a, ...) { va_list list; va_start(list, a); return va_arg(list, float); } int main() { return f(1, 2.0); }
