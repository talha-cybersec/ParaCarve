#include "aho.h"

#include <string.h>

int aho_build(aho_t *ac, const uint8_t *const *pats, const int *len, int npat)
{
    static int16_t go[AC_MAX_STATES][256]; /* trie edges, -1 = none */
    int fail[AC_MAX_STATES];

    if (npat > AC_MAX_PATTERNS) return -1;
    memset(ac, 0, sizeof *ac);
    memset(go, 0xFF, sizeof go);
    ac->nstates = 1;
    ac->npat = npat;

    /* 1. Build the trie. */
    for (int p = 0; p < npat; p++) {
        int s = 0;
        for (int i = 0; i < len[p]; i++) {
            uint8_t c = pats[p][i];
            if (go[s][c] < 0) {
                if (ac->nstates >= AC_MAX_STATES) return -1;
                go[s][c] = (int16_t)ac->nstates++;
            }
            s = go[s][c];
        }
        ac->out[s] |= 1u << p;
        ac->patlen[p] = len[p];
        if (len[p] > ac->maxlen) ac->maxlen = len[p];
    }

    /* 2. Breadth-first: failure links + complete DFA transitions. */
    int queue[AC_MAX_STATES], qh = 0, qt = 0;
    for (int c = 0; c < 256; c++) {
        if (go[0][c] >= 0) {
            fail[go[0][c]] = 0;
            queue[qt++] = go[0][c];
            ac->delta[0][c] = (uint16_t)go[0][c];
        } else {
            ac->delta[0][c] = 0;
        }
    }
    while (qh < qt) {
        int s = queue[qh++];
        ac->out[s] |= ac->out[fail[s]];
        for (int c = 0; c < 256; c++) {
            int t = go[s][c];
            if (t >= 0) {
                fail[t] = ac->delta[fail[s]][c];
                ac->delta[s][c] = (uint16_t)t;
                queue[qt++] = t;
            } else {
                ac->delta[s][c] = ac->delta[fail[s]][c];
            }
        }
    }
    return 0;
}
