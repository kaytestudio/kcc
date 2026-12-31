struct s { int x; }; int f(struct s a) { return a.x; } int main() { int (*p)(struct s) = f; return p(3); }
