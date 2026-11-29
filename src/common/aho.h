/* aho.h - Aho-Corasick multi-pattern matcher compiled into a full DFA.
 *
 * All file signatures (headers and footers of every type) go into ONE
 * automaton, so the disk image is scanned exactly once: each byte costs a
 * single table lookup  state = delta[state][byte],  independent of how many
 * signatures are searched for. */
#ifndef PC_AHO_H
#define PC_AHO_H

#include <stdint.h>

#define AC_MAX_STATES 256
#define AC_MAX_PATTERNS 32

typedef struct {
    uint16_t delta[AC_MAX_STATES][256]; /* DFA transition table          */
    uint32_t out[AC_MAX_STATES];        /* bitmask of patterns ending here */
    int nstates;
    int npat;
    int patlen[AC_MAX_PATTERNS];
    int maxlen;                         /* longest pattern (for chunk overlap) */
} aho_t;

/* pats[i] points to len[i] bytes. Returns 0 on success. */
int aho_build(aho_t *ac, const uint8_t *const *pats, const int *len, int npat);

#endif
