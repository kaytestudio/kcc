struct s { int a, b; } s; int main() { asm("nop" : : "r"(s)); return 0; }
