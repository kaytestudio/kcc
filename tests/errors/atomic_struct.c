struct s { int a; } x; int main() { __atomic_load_n(&x, 0); return 0; }
