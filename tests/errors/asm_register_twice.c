int main() {
    register int a asm("x3") = 1, b asm("x3") = 2;
    asm("nop" : : "r"(a), "r"(b));
    return 0;
}
