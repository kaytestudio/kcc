// Variables and functions shared between files, and inline functions.
// run_programs.sh also splits this file in two, to link kcc's code with the
// system compiler's.
int printf(const char *format, ...);

struct shared { int a; long b; };
struct unknown;
enum level { LOW, HIGH = 9 };

extern int counter;
extern int counter;
extern const char *name, letters[], *const words[2];
extern struct shared shared, *pointer;
extern enum level level;
extern unsigned char bytes[];
extern struct unknown opaque;
extern int missing __attribute__((weak));
extern int step(int by);
extern int values[3], unused_values[];
int missing_function(void) __attribute__((weak));
int replaced(void);
int not_defined_anywhere(int x);
static inline int unused(int x) { return not_defined_anywhere(x); }
static inline __attribute__((always_inline)) int three(void);
static __inline__ int four(void) { return three() + 1; }
static inline int three(void) { return 3; }

#ifndef CALLER_ONLY
int counter = 5;
const char *name = "kcc", letters[] = "abc", *const words[2] = {"one", "two"};
struct shared shared = {1, 2}, *pointer = &shared;
enum level level = HIGH;
unsigned char bytes[] = {1, 2, 250};
struct unknown { int x; } opaque = {42};
int values[3];
int values[];
int step(int by) { counter += by; values[1] = by; return counter; }
int first_of_opaque(struct unknown *u) { return u->x; }
#endif

#ifndef HELPER_ONLY
extern inline int doubled(int x) { return x * 2; }
int first_of_opaque(struct unknown *u);
static int own;
static int own;
extern int own;
int tentative;
int tentative = 8;
int *to_counter = &counter;
const char *to_letter = letters + 1;
int __attribute__((weak)) replaced(void) { return 6; }

int uses_local_extern(void) {
    extern int counter, values[3];
    extern int step(int by);
    return step(1) + counter + values[1];
}

int main(void) {
    printf("%d %s %s %s %s\n", counter, name, letters, words[1], to_letter);
    printf("%d %d\n", step(3), step(-1));
    printf("%d %ld %d %d\n", shared.a, pointer->b, pointer == &shared, level);
    counter++;
    shared.b = 7;
    bytes[1] += 3;
    printf("%d %ld %d %d\n", *to_counter, pointer->b, bytes[1], bytes[2]);
    printf("%d %d %d\n", first_of_opaque(&opaque), uses_local_extern(), values[1]);
    own += tentative;
    printf("%d %d %d %d %d\n", own, doubled(4), four(), replaced(), (int)sizeof(values));
    return 0;
}
#endif
