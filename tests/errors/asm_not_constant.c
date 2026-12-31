int main() { int x = 1; asm("nop" : : "i"(x)); return x; }
