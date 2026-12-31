#ifndef ARM_TIDY_H
#define ARM_TIDY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/** What a function leaves in registers for its caller. */
typedef struct {
    int size;           // bytes of x0 that matter: 0, 4 or 8
    bool is_record;     // x0 and x1 can both be used, whole
    uint32_t vectors;   // the vector registers that matter
} ArmResult;

/**
 * Writes a shorter version of a function's arm64 code. `code` is what the
 * generator made for the body, `frame` the size of its locals, and
 * `next_label` the first unused label number. Lines that start with \001 are
 * notes from the generator:
 *   \001call W X V    the next call reads these x registers (32 bits, all) and vector registers
 *   \001align N       the symbol whose address was just taken has this alignment
 *   \001asm R         inline assembly that reads these x registers follows, up to \001end
 */
void arm_tidy(FILE *out, const char *code, size_t length, int frame, int *next_label,
              const char *label_prefix, ArmResult result);

#endif
