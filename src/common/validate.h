/* validate.h - structural validators for each supported file type.
 *
 * A validator walks the file's internal structure from the header and
 * decides whether the bytes form a well-formed file, and where it ends.
 *
 * Validators read through a two-segment "view" so the same code checks both
 * a contiguous candidate (segment b empty) and a reassembled two-fragment
 * candidate  bytes[a] ++ bytes[b]  during bifragment gap carving, without
 * copying any data. */
#ifndef PC_VALIDATE_H
#define PC_VALIDATE_H

#include <stdint.h>

typedef struct {
    const uint8_t *a; uint64_t la;   /* fragment 1 (or the whole candidate) */
    const uint8_t *b; uint64_t lb;   /* fragment 2 (may be empty)           */
} view_t;

typedef struct {
    int ok;          /* 1 = well-formed file found                          */
    uint64_t len;    /* file length in view bytes (when ok)                 */
    uint64_t err;    /* view offset where the problem was detected          */
    int progressed;  /* got past the headers into the file body             */
    int truncated;   /* ran off the end of the view (no evidence of a splice)*/
    int weak;        /* only a weak (marker-level) check was possible:       
                        not reliable enough to accept a reassembly         */
} vres_t;

typedef vres_t (*validator_fn)(const view_t *v);

vres_t validate_jpeg(const view_t *v);
vres_t validate_png(const view_t *v);
vres_t validate_gif(const view_t *v);
vres_t validate_zip(const view_t *v);
/* PDF is checked against a known footer position (from the scan). */
vres_t validate_pdf(const uint8_t *p, uint64_t len_to_eof_end);

#endif
