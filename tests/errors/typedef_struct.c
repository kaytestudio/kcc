typedef struct { int a; } s; typedef struct { int a; } t;
int main() { s x = {1}; t y = {2}; x = y; return 0; }
