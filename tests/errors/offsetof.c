struct s { int a; }; int main() { return __builtin_offsetof(struct s, b); }
