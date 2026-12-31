int main() { int x = 1; asm("// %1" : : "r"(x)); return x; }
