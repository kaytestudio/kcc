int main() { int x = 1; asm("nop" : "=r"(x)); return x; }
