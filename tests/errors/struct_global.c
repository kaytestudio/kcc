struct s { int *a; }; int f(void); struct s x = {f()};
