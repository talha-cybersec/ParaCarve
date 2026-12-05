/* carve.h - the carving stages, written as independent functions over
 * ranges so that the sequential, OpenMP, pipeline and MPI versions can all
 * reuse them and only differ in HOW the work is divided.
 *
 *   1. BUILD    ac_build_signatures()        one automaton for all signatures
 *   2. SCAN     scan_range()                 every byte of [b,e) (+ overlap)
 *   3. PAIR     make_candidates()            headers -> candidates, PDF footers
 *   4. VALIDATE validate_candidate()         structural check, contiguous
 *   5. GAP      gapcarve_candidate()         bifragment recovery (JPEG, PNG)
 *   6. FILTER   filter_nested()              drop hits inside recovered files
 *   7. EXTRACT  extract_candidate()          SHA-256 (+ write file)
 *   8. ENTROPY  entropy_range()              Shannon entropy per block
 *   9. REPORT   write_report_json()
 */
#ifndef PC_CARVE_H
#define PC_CARVE_H

#include <stdint.h>
#include <stdio.h>

#include "aho.h"
#include "pc_util.h"
#include "validate.h"

typedef enum { FT_JPEG, FT_PNG, FT_GIF, FT_PDF, FT_ZIP, FT_COUNT } ftype_t;

typedef struct {
    const char *name;
    const char *ext;
    uint64_t maxsize;      /* largest file we try to carve                */
    int fragmentable;      /* bifragment gap carving supported            */
    validator_fn validate; /* NULL for PDF (footer-based)                 */
} ftinfo_t;

extern const ftinfo_t FT[FT_COUNT];

/* One signature in the automaton. */
typedef struct {
    ftype_t type;
    int is_footer;
} siginfo_t;

extern siginfo_t SIGINFO[AC_MAX_PATTERNS];

/* ---- options ---- */
typedef struct {
    uint64_t block;        /* allocation unit, bytes (4096)                    */
    int gap_carving;       /* 1 = try to recover two-fragment files            */
    uint32_t max_back;     /* split points tried, in blocks back from the error */
    uint32_t max_gap;      /* largest gap tried, in blocks                      */
    int write_files;       /* 0 = hash only, do not write recovered files       */
} carve_opts_t;

void carve_opts_default(carve_opts_t *o);

/* ---- scan results ---- */
typedef struct {
    uint64_t off;  /* offset of first byte of the signature */
    uint8_t pat;   /* pattern id                            */
} match_t;

typedef struct {
    match_t *v;
    size_t n, cap;
} matchvec_t;

void matchvec_push(matchvec_t *m, uint64_t off, uint8_t pat);
void matchvec_free(matchvec_t *m);

/* ---- candidates ---- */
enum { ST_PENDING = 0, ST_CONTIG = 1, ST_FRAG = 2, ST_FAILED = -1, ST_NESTED = -2 };

typedef struct {
    uint64_t start;      /* header offset in the image                    */
    uint64_t len;        /* total recovered length                         */
    uint64_t f1_len;     /* length of fragment 1 (== len if contiguous)    */
    uint64_t f2_off;     /* image offset of fragment 2 (0 if contiguous)   */
    uint64_t err;        /* validator error offset (relative to start)     */
    uint32_t configs;    /* gap-carving configurations tried               */
    int8_t status;
    uint8_t type;
    uint8_t progressed, truncated, weak;
    uint8_t sha[32];
} cand_t;

typedef struct {
    cand_t *v;
    size_t n, cap;
} candvec_t;

/* ---- stage functions ---- */
int ac_build_signatures(aho_t *ac);

/* Scan image bytes and record every signature whose FIRST byte lies in
 * [b, e). The automaton keeps reading up to (maxlen-1) bytes past e so a
 * signature that straddles the boundary is still found, and is owned by
 * exactly one range (the one containing its first byte): no duplicates. */
void scan_range(const aho_t *ac, const uint8_t *data, uint64_t size, uint64_t b, uint64_t e,
                matchvec_t *out);

/* Turn matches (sorted by offset) into candidates; collect PDF footers. */
void make_candidates(const matchvec_t *m, candvec_t *cands, u64vec_t *pdf_footers);

void validate_candidate(const image_t *img, const u64vec_t *pdf_footers, cand_t *c);
void gapcarve_candidate(const image_t *img, const carve_opts_t *o, cand_t *c);

/* Building blocks of gap carving, shared by the sequential and parallel
 * versions so that both search configurations in exactly the same order. */
uint64_t gap_space(const image_t *img, const carve_opts_t *o, const cand_t *c, uint64_t *emax);
int gap_try(const image_t *img, const carve_opts_t *o, const cand_t *c, uint64_t emax, uint64_t k,
            vres_t *r, uint64_t *l1, uint64_t *f2);
void gap_accept(cand_t *c, uint64_t len, uint64_t l1, uint64_t f2);
size_t filter_nested(candvec_t *cands);

/* Hash (and optionally write) one recovered candidate. Returns bytes. */
uint64_t extract_candidate(const image_t *img, cand_t *c, const char *outdir, int write);

/* Entropy of blocks [bb, eb): map[i] = round(H * 255 / 8), hist[k] counts
 * blocks with H in [k, k+1) bits/byte. */
void entropy_range(const uint8_t *data, uint64_t size, uint64_t block, uint64_t bb, uint64_t eb,
                   uint8_t *map, uint64_t hist[8]);

/* ---- timings and report ---- */
typedef struct {
    double map, build, scan, pair, validate, gap, filter, extract, entropy, report, total;
} timings_t;

typedef struct {
    const char *image_path;
    const char *version;   /* "seq", "omp", ... */
    int workers;           /* threads or ranks */
    uint64_t image_size;
    uint64_t block;
    size_t nmatches, ncand, ncontig, nfrag, nnested;
    uint64_t gap_configs;
    uint64_t recovered_bytes;
    uint64_t ent_hist[8];
    timings_t t;
} run_summary_t;

int write_report_json(const char *path, const run_summary_t *s, const candvec_t *c);
void print_timing_line(FILE *f, const run_summary_t *s);

#endif
