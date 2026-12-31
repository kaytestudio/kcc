int main() { int x = 1; asm("nop" : : "w"(x)); return x; }
