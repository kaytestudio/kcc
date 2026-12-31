int main() { int x __attribute__((section("__DATA,__x"))) = 1; return x; }
