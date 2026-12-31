int main() { int x = 1; asm("// %[y]" : : [x] "r"(x)); return x; }
