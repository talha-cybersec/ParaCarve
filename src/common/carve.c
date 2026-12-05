#include "carve.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"

#define MB (1024ull * 1024ull)

const ftinfo_t FT[FT_COUNT] = {
    [FT_JPEG] = {"jpeg", "jpg", 20 * MB, 1, validate_jpeg},
    [FT_PNG]  = {"png", "png", 20 * MB, 1, validate_png},
    [FT_GIF]  = {"gif", "gif", 20 * MB, 0, validate_gif},
    [FT_PDF]  = {"pdf", "pdf", 50 * MB, 0, NULL},
    [FT_ZIP]  = {"zip", "zip", 100 * MB, 0, validate_zip},
};

/* ---------------- signature database ---------------- */

typedef struct {
    ftype_t type;
    int is_footer;
    int len;
    uint8_t bytes[16];
} sigdef_t;

static const sigdef_t SIGS[] = {
    {FT_JPEG, 0, 3, {0xFF, 0xD8, 0xFF}},
    {FT_PNG, 0, 8, {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}},
    {FT_GIF, 0, 6, {'G', 'I', 'F', '8', '7', 'a'}},
    {FT_GIF, 0, 6, {'G', 'I', 'F', '8', '9', 'a'}},
    {FT_PDF, 0, 5, {'%', 'P', 'D', 'F', '-'}},
    {FT_PDF, 1, 5, {'%', '%', 'E', 'O', 'F'}},
    {FT_ZIP, 0, 4, {'P', 'K', 0x03, 0x04}},
};
#define NSIGS ((int)(sizeof SIGS / sizeof SIGS[0]))

siginfo_t SIGINFO[AC_MAX_PATTERNS];

int ac_build_signatures(aho_t *ac)
{
    const uint8_t *p[NSIGS];
    int l[NSIGS];
    for (int i = 0; i < NSIGS; i++) {
        p[i] = SIGS[i].bytes;
        l[i] = SIGS[i].len;
        SIGINFO[i].type = SIGS[i].type;
        SIGINFO[i].is_footer = SIGS[i].is_footer;
    }
    return aho_build(ac, p, l, NSIGS);
}

void carve_opts_default(carve_opts_t *o)
{
    o->block = 4096;
    o->gap_carving = 1;
    o->max_back = 32;
    o->max_gap = 64;
    o->write_files = 1;
}

/* ---------------- dynamic arrays ---------------- */

void matchvec_push(matchvec_t *m, uint64_t off, uint8_t pat)
{
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 1024;
        m->v = pc_xrealloc(m->v, m->cap * sizeof *m->v);
    }
    m->v[m->n].off = off;
    m->v[m->n].pat = pat;
    m->n++;
}

void matchvec_free(matchvec_t *m)
{
    free(m->v);
    memset(m, 0, sizeof *m);
}

static cand_t *cand_push(candvec_t *c)
{
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 1024;
        c->v = pc_xrealloc(c->v, c->cap * sizeof *c->v);
    }
    cand_t *x = &c->v[c->n++];
    memset(x, 0, sizeof *x);
    return x;
}

/* ---------------- 2. SCAN ---------------- */

void scan_range(const aho_t *ac, const uint8_t *data, uint64_t size, uint64_t b, uint64_t e,
                matchvec_t *out)
{
    if (e > size) e = size;
    uint64_t stop = e + (uint64_t)ac->maxlen - 1;
    if (stop > size) stop = size;
    unsigned st = 0;
    for (uint64_t i = b; i < stop; i++) {
        st = ac->delta[st][data[i]];
        uint32_t o = ac->out[st];
        if (__builtin_expect(o != 0, 0)) {
            while (o) {
                int p = __builtin_ctz(o);
                o &= o - 1;
                uint64_t start = i + 1 - (uint64_t)ac->patlen[p];
                if (start >= b && start < e) matchvec_push(out, start, (uint8_t)p);
            }
        }
    }
}

/* ---------------- 3. PAIR ---------------- */

void make_candidates(const matchvec_t *m, candvec_t *cands, u64vec_t *pdf_footers)
{
    for (size_t i = 0; i < m->n; i++) {
        const siginfo_t *si = &SIGINFO[m->v[i].pat];
        if (si->is_footer) {
            if (si->type == FT_PDF) u64vec_push(pdf_footers, m->v[i].off);
            continue;
        }
        cand_t *c = cand_push(cands);
        c->start = m->v[i].off;
        c->type = (uint8_t)si->type;
        c->status = ST_PENDING;
    }
}

/* ---------------- 4. VALIDATE (contiguous) ---------------- */

static size_t lower_bound(const u64vec_t *a, uint64_t x)
{
    size_t lo = 0, hi = a->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (a->v[mid] < x) lo = mid + 1; else hi = mid;
    }
    return lo;
}

void validate_candidate(const image_t *img, const u64vec_t *pdf_footers, cand_t *c)
{
    const ftinfo_t *ti = &FT[c->type];
    uint64_t avail = img->size - c->start;
    uint64_t lim = avail < ti->maxsize ? avail : ti->maxsize;

    if (c->type == FT_PDF) {
        /* Pair the header with the following %%EOF footers (nearest first). */
        size_t k = lower_bound(pdf_footers, c->start + 8);
        for (int tries = 0; k < pdf_footers->n && tries < 16; k++, tries++) {
            uint64_t end = pdf_footers->v[k] + 5;
            if (end - c->start > lim) break;
            vres_t r = validate_pdf(img->data + c->start, end - c->start);
            if (r.ok) {
                /* include the end-of-line after %%EOF, if present */
                if (end < img->size && img->data[end] == '\r') end++;
                if (end < img->size && img->data[end] == '\n') end++;
                c->status = ST_CONTIG;
                c->len = c->f1_len = end - c->start;
                return;
            }
        }
        c->status = ST_FAILED;
        return;
    }

    view_t v = {img->data + c->start, lim, NULL, 0};
    vres_t r = ti->validate(&v);
    if (r.ok) {
        c->status = ST_CONTIG;
        c->len = c->f1_len = r.len;
    } else {
        c->status = ST_FAILED;
        c->err = r.err;
        c->progressed = (uint8_t)r.progressed;
        c->truncated = (uint8_t)r.truncated;
        c->weak = (uint8_t)r.weak;
    }
}

/* ---------------- 5. BIFRAGMENT GAP CARVING ----------------
 * The file was valid up to the error point, so it was probably split at a
 * block boundary  e  at or before the error, followed by  g  blocks of
 * unrelated data, then the rest of the file. Try split points from the
 * error point backwards, and for each split all gap sizes, and validate the
 * reassembled  [start, e) ++ [e + g*B, ...). First valid configuration wins.
 * Each configuration is an independent validation: this is the CPU-heavy,
 * embarrassingly parallel part of the problem.
 * Only attempted when the validator can check the data strongly (PNG CRCs,
 * JPEG Huffman decoding): a weak check would accept wrong splices. */

/* The search space of one candidate, numbered k = 0, 1, 2, ... in the
 * sequential search order: k = i * max_gap + (g - 1), where split point
 * e_i = emax - i*B (going back from the error) and gap g = 1..max_gap.
 * Returns the number of indices (0 = candidate not eligible). */
uint64_t gap_space(const image_t *img, const carve_opts_t *o, const cand_t *c, uint64_t *emax_out)
{
    const ftinfo_t *ti = &FT[c->type];
    const uint64_t B = o->block;
    (void)img;
    if (c->status != ST_FAILED || !ti->fragmentable || !c->progressed || c->truncated) return 0;
    if (c->weak) return 0;           /* e.g. arithmetic JPEG: cannot verify a reassembly */
    if (c->err < B) return 0;

    /* +1: a decoder may report the error one byte early, when the byte
     * before the split is 0xFF and it had to look at the next byte. */
    uint64_t emax = (c->start + c->err + 1) / B * B;
    uint64_t back = (uint64_t)o->max_back * B;
    uint64_t emin = emax > back ? emax - back : 0;
    uint64_t lo = emin > c->start + 1 ? emin : c->start + 1;   /* e > start, e >= emin */
    if (emax < lo) return 0;
    uint64_t ne = (emax - lo) / B + 1;
    *emax_out = emax;
    return ne * (uint64_t)o->max_gap;
}

/* Try configuration k. Returns -1 if k is not a usable configuration
 * (fragment past the end of the image or too long), else 1 if the
 * reassembled file validates, 0 if not. */
int gap_try(const image_t *img, const carve_opts_t *o, const cand_t *c, uint64_t emax, uint64_t k,
            vres_t *r, uint64_t *l1_out, uint64_t *f2_out)
{
    const ftinfo_t *ti = &FT[c->type];
    const uint64_t B = o->block;
    uint64_t i = k / o->max_gap, g = k % o->max_gap + 1;
    uint64_t e = emax - i * B;
    uint64_t l1 = e - c->start;
    if (l1 >= ti->maxsize) return -1;
    uint64_t f2 = e + g * B;
    if (f2 >= img->size) return -1;
    uint64_t l2 = ti->maxsize - l1;
    if (l2 > img->size - f2) l2 = img->size - f2;
    view_t v = {img->data + c->start, l1, img->data + f2, l2};
    *r = ti->validate(&v);
    *l1_out = l1;
    *f2_out = f2;
    return (r->ok && r->len > l1) ? 1 : 0;
}

void gap_accept(cand_t *c, uint64_t len, uint64_t l1, uint64_t f2)
{
    c->status = ST_FRAG;
    c->len = len;
    c->f1_len = l1;
    c->f2_off = f2;
}

void gapcarve_candidate(const image_t *img, const carve_opts_t *o, cand_t *c)
{
    uint64_t emax = 0, nk = gap_space(img, o, c, &emax);
    for (uint64_t k = 0; k < nk; k++) {
        vres_t r;
        uint64_t l1, f2;
        int t = gap_try(img, o, c, emax, k, &r, &l1, &f2);
        if (t < 0) continue;
        c->configs++;
        if (t == 1) { gap_accept(c, r.len, l1, f2); return; }
    }
}

/* ---------------- 6. FILTER nested detections ----------------
 * A header found inside an already-recovered file (e.g. a thumbnail) is
 * not reported as a separate file. */

typedef struct { uint64_t s, e; } ival_t;

static int ival_cmp(const void *a, const void *b)
{
    const ival_t *x = a, *y = b;
    return (x->s > y->s) - (x->s < y->s);
}

size_t filter_nested(candvec_t *cands)
{
    size_t ni = 0;
    ival_t *iv = pc_xmalloc((2 * cands->n + 1) * sizeof *iv);
    for (size_t i = 0; i < cands->n; i++) {
        cand_t *c = &cands->v[i];
        if (c->status != ST_CONTIG && c->status != ST_FRAG) continue;
        iv[ni++] = (ival_t){c->start, c->start + c->f1_len};
        if (c->status == ST_FRAG) iv[ni++] = (ival_t){c->f2_off, c->f2_off + (c->len - c->f1_len)};
    }
    qsort(iv, ni, sizeof *iv, ival_cmp);
    uint64_t *pmax = pc_xmalloc((ni + 1) * sizeof *pmax); /* prefix max of ends */
    for (size_t i = 0; i < ni; i++) pmax[i] = (i && pmax[i - 1] > iv[i].e) ? pmax[i - 1] : iv[i].e;

    size_t dropped = 0;
    for (size_t i = 0; i < cands->n; i++) {
        cand_t *c = &cands->v[i];
        if (c->status != ST_CONTIG && c->status != ST_FRAG) continue;
        size_t lo = 0, hi = ni; /* intervals starting strictly before c->start */
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (iv[mid].s < c->start) lo = mid + 1; else hi = mid;
        }
        if (lo > 0 && pmax[lo - 1] > c->start) {
            c->status = ST_NESTED;
            dropped++;
        }
    }
    free(pmax);
    free(iv);
    return dropped;
}

/* ---------------- 7. EXTRACT ---------------- */

uint64_t extract_candidate(const image_t *img, cand_t *c, const char *outdir, int write)
{
    if (c->status != ST_CONTIG && c->status != ST_FRAG) return 0;
    const uint8_t *p1 = img->data + c->start;
    uint64_t l1 = c->f1_len;
    const uint8_t *p2 = c->status == ST_FRAG ? img->data + c->f2_off : NULL;
    uint64_t l2 = c->status == ST_FRAG ? c->len - c->f1_len : 0;

    sha256_ctx h;
    sha256_init(&h);
    sha256_update(&h, p1, (size_t)l1);
    if (l2) sha256_update(&h, p2, (size_t)l2);
    sha256_final(&h, c->sha);

    if (write) {
        char path[4096];
        snprintf(path, sizeof path, "%s/%s/%012llu.%s", outdir, FT[c->type].ext,
                 (unsigned long long)c->start, FT[c->type].ext);
        FILE *f = fopen(path, "wb");
        if (!f) pc_die("cannot write %s", path);
        fwrite(p1, 1, (size_t)l1, f);
        if (l2) fwrite(p2, 1, (size_t)l2, f);
        fclose(f);
    }
    return c->len;
}

/* ---------------- 8. ENTROPY ---------------- */

void entropy_range(const uint8_t *data, uint64_t size, uint64_t block, uint64_t bb, uint64_t eb,
                   uint8_t *map, uint64_t hist[8])
{
    /* H = log2(n) - (1/n) * sum c*log2(c); c*log2(c) is tabulated. */
    double *clog = pc_xmalloc((block + 1) * sizeof *clog);
    clog[0] = 0;
    for (uint64_t c = 1; c <= block; c++) clog[c] = (double)c * log2((double)c);
    uint32_t cnt[256];

    for (uint64_t bi = bb; bi < eb; bi++) {
        uint64_t off = bi * block;
        uint64_t n = size - off < block ? size - off : block;
        memset(cnt, 0, sizeof cnt);
        const uint8_t *p = data + off;
        for (uint64_t i = 0; i < n; i++) cnt[p[i]]++;
        double s = 0;
        for (int k = 0; k < 256; k++) s += clog[cnt[k]];
        double H = log2((double)n) - s / (double)n;
        if (H < 0) H = 0;
        int q = (int)(H * 255.0 / 8.0 + 0.5);
        map[bi] = (uint8_t)(q > 255 ? 255 : q);
        int bin = (int)H;
        hist[bin > 7 ? 7 : bin]++;
    }
    free(clog);
}

/* ---------------- 9. REPORT ---------------- */

int write_report_json(const char *path, const run_summary_t *s, const candvec_t *c)
{
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    const timings_t *t = &s->t;
    fprintf(f, "{\n  \"tool\": \"ParaCarve\",\n  \"version\": \"%s\",\n  \"workers\": %d,\n",
            s->version, s->workers);
    fprintf(f, "  \"image\": \"%s\",\n  \"image_size\": %llu,\n  \"block\": %llu,\n",
            s->image_path, (unsigned long long)s->image_size, (unsigned long long)s->block);
    fprintf(f,
            "  \"stats\": {\"matches\": %zu, \"candidates\": %zu, \"contiguous\": %zu, "
            "\"fragmented\": %zu, \"nested_dropped\": %zu, \"gap_configs\": %llu, "
            "\"recovered_bytes\": %llu},\n",
            s->nmatches, s->ncand, s->ncontig, s->nfrag, s->nnested,
            (unsigned long long)s->gap_configs, (unsigned long long)s->recovered_bytes);
    fprintf(f, "  \"entropy_hist_bits\": [");
    for (int k = 0; k < 8; k++) fprintf(f, "%s%llu", k ? ", " : "", (unsigned long long)s->ent_hist[k]);
    fprintf(f, "],\n");
    fprintf(f,
            "  \"timings_s\": {\"map\": %.6f, \"build\": %.6f, \"scan\": %.6f, \"pair\": %.6f, "
            "\"validate\": %.6f, \"gap\": %.6f, \"filter\": %.6f, \"extract\": %.6f, "
            "\"entropy\": %.6f, \"report\": %.6f, \"total\": %.6f},\n",
            t->map, t->build, t->scan, t->pair, t->validate, t->gap, t->filter, t->extract,
            t->entropy, t->report, t->total);
    fprintf(f, "  \"files\": [");
    int first = 1;
    for (size_t i = 0; i < c->n; i++) {
        const cand_t *x = &c->v[i];
        if (x->status != ST_CONTIG && x->status != ST_FRAG) continue;
        char hex[65];
        sha256_hex(x->sha, hex);
        fprintf(f, "%s\n    {\"type\": \"%s\", \"offset\": %llu, \"length\": %llu, \"sha256\": \"%s\", ",
                first ? "" : ",", FT[x->type].name, (unsigned long long)x->start,
                (unsigned long long)x->len, hex);
        if (x->status == ST_FRAG)
            fprintf(f, "\"fragments\": [[%llu, %llu], [%llu, %llu]], \"gap_configs\": %u}",
                    (unsigned long long)x->start, (unsigned long long)x->f1_len,
                    (unsigned long long)x->f2_off, (unsigned long long)(x->len - x->f1_len),
                    x->configs);
        else
            fprintf(f, "\"fragments\": [[%llu, %llu]]}", (unsigned long long)x->start,
                    (unsigned long long)x->len);
        first = 0;
    }
    fprintf(f, "\n  ]\n}\n");
    return fclose(f);
}

void print_timing_line(FILE *f, const run_summary_t *s)
{
    const timings_t *t = &s->t;
    fprintf(f,
            "PC_TIMING {\"version\": \"%s\", \"workers\": %d, \"image_size\": %llu, "
            "\"files\": %zu, \"fragmented\": %zu, \"gap_configs\": %llu, "
            "\"map\": %.6f, \"build\": %.6f, \"scan\": %.6f, \"pair\": %.6f, \"validate\": %.6f, "
            "\"gap\": %.6f, \"filter\": %.6f, \"extract\": %.6f, \"entropy\": %.6f, "
            "\"report\": %.6f, \"total\": %.6f}\n",
            s->version, s->workers, (unsigned long long)s->image_size, s->ncontig + s->nfrag,
            s->nfrag, (unsigned long long)s->gap_configs, t->map, t->build, t->scan, t->pair,
            t->validate, t->gap, t->filter, t->extract, t->entropy, t->report, t->total);
}
