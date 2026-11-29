#include "validate.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "crc32.h"

/* ---------- view helpers ---------- */

static inline uint64_t vlen(const view_t *v) { return v->la + v->lb; }

/* Byte at view offset i, or -1 past the end. */
static inline int vget(const view_t *v, uint64_t i)
{
    if (i < v->la) return v->a[i];
    i -= v->la;
    if (i < v->lb) return v->b[i];
    return -1;
}

/* Offset of the next 0xFF at or after pos (vlen if none). Uses memchr. */
static uint64_t vfind_ff(const view_t *v, uint64_t pos)
{
    if (pos < v->la) {
        const uint8_t *p = memchr(v->a + pos, 0xFF, (size_t)(v->la - pos));
        if (p) return (uint64_t)(p - v->a);
        pos = v->la;
    }
    uint64_t j = pos - v->la;
    if (j < v->lb) {
        const uint8_t *p = memchr(v->b + j, 0xFF, (size_t)(v->lb - j));
        if (p) return v->la + (uint64_t)(p - v->b);
    }
    return vlen(v);
}

static uint32_t rd32be(const view_t *v, uint64_t p)
{
    return (uint32_t)vget(v, p) << 24 | (uint32_t)vget(v, p + 1) << 16 |
           (uint32_t)vget(v, p + 2) << 8 | (uint32_t)vget(v, p + 3);
}
static uint32_t rd16le(const view_t *v, uint64_t p)
{
    return (uint32_t)vget(v, p) | (uint32_t)vget(v, p + 1) << 8;
}
static uint32_t rd32le(const view_t *v, uint64_t p)
{
    return rd16le(v, p) | rd16le(v, p + 2) << 16;
}

/* CRC-32 over view bytes [off, off+n), crossing the segment boundary. */
static uint32_t vcrc(const view_t *v, uint64_t off, uint64_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    if (off < v->la) {
        uint64_t k = v->la - off < n ? v->la - off : n;
        c = crc32_update(c, v->a + off, (size_t)k);
        off += k;
        n -= k;
    }
    if (n) c = crc32_update(c, v->b + (off - v->la), (size_t)n);
    return c ^ 0xFFFFFFFFu;
}

/* ---------- JPEG ----------
 * SOI, then marker segments (FF xx + 2-byte length). After SOS comes the
 * entropy-coded (Huffman) image data.
 *
 * For Huffman-coded JPEGs - baseline/sequential (SOF0/SOF1) and
 * progressive (SOF2), i.e. practically all photos - we really DECODE the
 * Huffman data: every 8x8 block's
 * DC and AC codes must be valid codes of the declared tables, the AC index
 * must never pass 63, restart markers must appear exactly where DRI says,
 * and the number of MCUs must match the image size from SOF. Random or
 * wrongly spliced data fails this almost immediately, which is what makes
 * fragment reassembly reliable (Garfinkel's "fast object validation").
 *
 * Rare arithmetic-coded / lossless JPEGs fall back to a marker-level check: inside the
 * entropy data 0xFF may only be followed by 00, D0-D7, FF, D9 or the next
 * marker segment. */

typedef struct {
    int present;
    uint8_t val[256];
    int32_t mincode[17], maxcode[17], valptr[17];
} huff_t;

typedef struct {
    int sof;                  /* 0 none, 1 sequential Huffman, 3 progressive Huffman, 2 other */
    int X, Y, nf;
    int cid[4], H[4], V[4];
    int hmax, vmax;
    int ri;                   /* restart interval (MCUs), 0 = none */
    huff_t dc[4], ac[4];
    uint64_t *nz[4];          /* progressive: per block, bit k = coefficient k non-zero */
    uint64_t nzn[4];
} jstate_t;

typedef struct {
    const view_t *v;
    uint64_t pos;    /* next byte to load                       */
    int cur, nbits;  /* current byte and bits left in it        */
    int fail;        /* 1 = hit a marker/end inside the data    */
} bitrd_t;

static int jpeg_marker_ok(int m)
{
    if (m >= 0xC0 && m <= 0xCF) return m != 0xC8;    /* SOFn, DHT, DAC   */
    if (m >= 0xE0 && m <= 0xEF) return 1;            /* APPn             */
    return m == 0xDA || m == 0xDB || m == 0xDC || m == 0xDD || m == 0xDE || m == 0xDF ||
           m == 0xFE;                                /* SOS DQT DNL DRI ... COM */
}

static inline int getbit(bitrd_t *b)
{
    if (b->nbits == 0) {
        int c = vget(b->v, b->pos);
        if (c < 0) { b->fail = 1; return 0; }
        if (c == 0xFF) {
            int nx = vget(b->v, b->pos + 1);
            if (nx != 0x00) { b->fail = 1; return 0; }  /* marker inside data */
            b->pos += 2;
        } else {
            b->pos += 1;
        }
        b->cur = c;
        b->nbits = 8;
    }
    return (b->cur >> --b->nbits) & 1;
}

static inline int getbits(bitrd_t *b, int n)
{
    int x = 0;
    while (n--) x = (x << 1) | getbit(b);
    return x;
}

/* Canonical Huffman decode, one bit at a time. -1 = invalid code. */
static inline int hdecode(bitrd_t *b, const huff_t *h)
{
    int32_t code = 0;
    for (int l = 1; l <= 16; l++) {
        code = (code << 1) | getbit(b);
        if (b->fail) return -1;
        if (h->maxcode[l] >= 0 && code <= h->maxcode[l] && code >= h->mincode[l])
            return h->val[h->valptr[l] + code - h->mincode[l]];
    }
    return -1;
}

static int build_huff(huff_t *h, const uint8_t bits[17], const uint8_t *vals, int nvals)
{
    int32_t code = 0;
    int k = 0;
    for (int l = 1; l <= 16; l++) {
        h->valptr[l] = k;
        h->mincode[l] = code;
        code += bits[l];
        k += bits[l];
        h->maxcode[l] = bits[l] ? code - 1 : -1;
        if (code > (1 << l)) return -1;               /* over-subscribed */
        code <<= 1;
    }
    if (k != nvals || k > 256) return -1;
    memcpy(h->val, vals, (size_t)nvals);
    h->present = 1;
    return 0;
}

/* Parse a DHT segment body [p, p+len). */
static int parse_dht(const view_t *v, uint64_t p, uint64_t len, jstate_t *js)
{
    uint64_t end = p + len;
    while (p < end) {
        int tcth = vget(v, p++);
        int tc = tcth >> 4, th = tcth & 15;
        if (tc > 1 || th > 3) return -1;
        uint8_t bits[17] = {0};
        int total = 0;
        for (int l = 1; l <= 16; l++) { bits[l] = (uint8_t)vget(v, p++); total += bits[l]; }
        if (total > 256 || p + (uint64_t)total > end) return -1;
        uint8_t vals[256];
        for (int i = 0; i < total; i++) vals[i] = (uint8_t)vget(v, p++);
        if (build_huff(tc ? &js->ac[th] : &js->dc[th], bits, vals, total) != 0) return -1;
    }
    return 0;
}

static int parse_sof(const view_t *v, uint64_t p, uint64_t len, int m, jstate_t *js)
{
    if (len < 6) return -1;
    js->Y = (int)(vget(v, p + 1) << 8 | vget(v, p + 2));
    js->X = (int)(vget(v, p + 3) << 8 | vget(v, p + 4));
    js->nf = vget(v, p + 5);
    if (js->X <= 0 || js->Y <= 0 || js->nf < 1 || js->nf > 4 || len < 6 + 3 * (uint64_t)js->nf)
        return -1;
    js->hmax = js->vmax = 1;
    for (int i = 0; i < js->nf; i++) {
        js->cid[i] = vget(v, p + 6 + 3 * (uint64_t)i);
        int hv = vget(v, p + 7 + 3 * (uint64_t)i);
        js->H[i] = hv >> 4;
        js->V[i] = hv & 15;
        if (js->H[i] < 1 || js->H[i] > 4 || js->V[i] < 1 || js->V[i] > 4) return -1;
        if (js->H[i] > js->hmax) js->hmax = js->H[i];
        if (js->V[i] > js->vmax) js->vmax = js->V[i];
    }
    js->sof = (m == 0xC0 || m == 0xC1) ? 1 : (m == 0xC2) ? 3 : 2;
    return 0;
}

static int decode_block(bitrd_t *b, const huff_t *dc, const huff_t *ac)
{
    int s = hdecode(b, dc);
    if (s < 0 || s > 11) return -1;
    getbits(b, s);
    for (int k = 1; k < 64;) {
        int rs = hdecode(b, ac);
        if (rs < 0) return -1;
        int r = rs >> 4, sz = rs & 15;
        if (sz == 0) {
            if (r != 15) break;          /* EOB */
            k += 16;                     /* ZRL */
            if (k > 64) return -1;
            continue;
        }
        if (sz > 10) return -1;
        k += r;
        if (k > 63) return -1;
        getbits(b, sz);
        k++;
    }
    return b->fail ? -1 : 0;
}

/* Progressive scans (T.81 Annex G), following the decoding procedure of
 * the IJG libjpeg reference decoder: DC first / DC refinement /
 * AC first (with end-of-band runs) / AC refinement (needs to know which
 * coefficients are already non-zero, kept as a 64-bit mask per block). */

static int prog_dc_first(bitrd_t *b, const huff_t *dc)
{
    int s = hdecode(b, dc);
    if (s < 0 || s > 11) return -1;
    getbits(b, s);
    return b->fail ? -1 : 0;
}

static int prog_ac_first(bitrd_t *b, const huff_t *ac, int Ss, int Se, uint32_t *eobrun, uint64_t *nz)
{
    if (*eobrun > 0) { (*eobrun)--; return 0; }
    for (int k = Ss; k <= Se; k++) {
        int rs = hdecode(b, ac);
        if (rs < 0) return -1;
        int r = rs >> 4, sz = rs & 15;
        if (sz) {
            k += r;
            if (k > Se || sz > 10) return -1;
            getbits(b, sz);
            *nz |= 1ull << k;
        } else if (r == 15) {
            k += 15;                                   /* ZRL: 16 zeros */
            if (k > Se) return -1;
        } else {
            *eobrun = 1u << r;
            if (r) *eobrun += (uint32_t)getbits(b, r);
            (*eobrun)--;
            break;
        }
    }
    return b->fail ? -1 : 0;
}

static int prog_ac_refine(bitrd_t *b, const huff_t *ac, int Ss, int Se, uint32_t *eobrun, uint64_t *nz)
{
    int k = Ss;
    if (*eobrun == 0) {
        for (; k <= Se; k++) {
            int rs = hdecode(b, ac);
            if (rs < 0) return -1;
            int r = rs >> 4, sz = rs & 15;
            if (sz) {
                if (sz != 1) return -1;
                getbit(b);                             /* sign of new coefficient */
            } else if (r != 15) {
                *eobrun = 1u << r;
                if (r) *eobrun += (uint32_t)getbits(b, r);
                break;
            }
            do {                                       /* skip r zero coefficients, */
                if (*nz >> k & 1) getbit(b);           /* refining non-zero ones    */
                else if (--r < 0) break;
                k++;
            } while (k <= Se);
            if (sz) {
                if (k > Se) return -1;
                *nz |= 1ull << k;
            }
        }
    }
    if (*eobrun > 0) {
        for (; k <= Se; k++) if (*nz >> k & 1) getbit(b);
        (*eobrun)--;
    }
    return b->fail ? -1 : 0;
}

/* Decode one Huffman scan whose header body starts at hdr; data starts at
 * *pp. On success *pp is just after the scan's last data byte (a marker
 * must follow). On failure returns -1 with *pp at the detection point. */
static int decode_scan(const view_t *v, uint64_t *pp, uint64_t hdr, jstate_t *js)
{
    int ns = vget(v, hdr);
    if (ns < 1 || ns > js->nf) return -1;
    int comp[4], nb[4];
    const huff_t *dct[4], *act[4];
    uint64_t q = hdr + 1 + 2 * (uint64_t)ns;
    int Ss = vget(v, q), Se = vget(v, q + 1), AhAl = vget(v, q + 2);
    int Ah = AhAl >> 4;
    int prog = js->sof == 3;
    int dcscan = prog && Ss == 0;

    if (prog) {
        if (dcscan ? Se != 0 : (Ss < 1 || Se < Ss || Se > 63 || ns != 1)) return -1;
    }
    for (int i = 0; i < ns; i++) {
        int cs = vget(v, hdr + 1 + 2 * (uint64_t)i), t = vget(v, hdr + 2 + 2 * (uint64_t)i);
        int ci = -1;
        for (int k = 0; k < js->nf; k++) if (js->cid[k] == cs) ci = k;
        if (ci < 0) return -1;
        int td = t >> 4, ta = t & 15;
        if (td > 3 || ta > 3) return -1;
        int need_dc = !prog || (dcscan && Ah == 0), need_ac = !prog || !dcscan;
        if ((need_dc && !js->dc[td].present) || (need_ac && !js->ac[ta].present)) return -1;
        comp[i] = ci;
        dct[i] = &js->dc[td];
        act[i] = &js->ac[ta];
    }

    uint64_t nmcu;
    if (ns == 1) {
        int c = comp[0];
        uint64_t cw = ((uint64_t)js->X * (uint64_t)js->H[c] + (uint64_t)js->hmax - 1) / (uint64_t)js->hmax;
        uint64_t ch = ((uint64_t)js->Y * (uint64_t)js->V[c] + (uint64_t)js->vmax - 1) / (uint64_t)js->vmax;
        nmcu = ((cw + 7) / 8) * ((ch + 7) / 8);
        nb[0] = 1;
    } else {
        uint64_t mx = ((uint64_t)js->X + 8 * (uint64_t)js->hmax - 1) / (8 * (uint64_t)js->hmax);
        uint64_t my = ((uint64_t)js->Y + 8 * (uint64_t)js->vmax - 1) / (8 * (uint64_t)js->vmax);
        nmcu = mx * my;
        for (int i = 0; i < ns; i++) nb[i] = js->H[comp[i]] * js->V[comp[i]];
    }

    uint64_t *nz = NULL;
    if (prog && !dcscan) {                            /* AC scan: one component */
        int c = comp[0];
        if (!js->nz[c]) {
            js->nz[c] = calloc((size_t)nmcu, sizeof(uint64_t));
            if (!js->nz[c]) return -1;
            js->nzn[c] = nmcu;
        }
        if (js->nzn[c] != nmcu) return -1;
        nz = js->nz[c];
    }

    bitrd_t b = {v, *pp, 0, 0, 0};
    int rst = 0;
    uint32_t eobrun = 0;
    for (uint64_t m = 0; m < nmcu; m++) {
        if (js->ri && m && m % (uint64_t)js->ri == 0) {
            /* byte-align (padding must be 1-bits), then expect RSTn */
            if (b.nbits && (b.cur & ((1 << b.nbits) - 1)) != ((1 << b.nbits) - 1)) { *pp = b.pos; return -1; }
            b.nbits = 0;
            if (vget(v, b.pos) != 0xFF || vget(v, b.pos + 1) != 0xD0 + rst) { *pp = b.pos; return -1; }
            b.pos += 2;
            rst = (rst + 1) & 7;
            eobrun = 0;
        }
        for (int i = 0; i < ns; i++)
            for (int k = 0; k < nb[i]; k++) {
                int rc;
                if (!prog)              rc = decode_block(&b, dct[i], act[i]);
                else if (dcscan)        rc = Ah == 0 ? prog_dc_first(&b, dct[i]) : (getbit(&b), b.fail ? -1 : 0);
                else if (Ah == 0)       rc = prog_ac_first(&b, act[i], Ss, Se, &eobrun, &nz[m]);
                else                    rc = prog_ac_refine(&b, act[i], Ss, Se, &eobrun, &nz[m]);
                if (rc != 0) { *pp = b.pos; return -1; }
            }
    }
    if (b.nbits && (b.cur & ((1 << b.nbits) - 1)) != ((1 << b.nbits) - 1)) { *pp = b.pos; return -1; }
    *pp = b.pos;
    return 0;
}

static vres_t jpeg_walk(const view_t *v, jstate_t *js)
{
    vres_t r = {0};
    uint64_t n = vlen(v), p = 2;
    int seen_sos = 0;

    if (vget(v, 0) != 0xFF || vget(v, 1) != 0xD8) return r;

    for (;;) {
        int c = vget(v, p);
        if (c < 0) { r.err = n; r.truncated = 1; return r; }
        if (c != 0xFF) { r.err = p; return r; }
        while (c == 0xFF) c = vget(v, ++p);          /* fill bytes */
        if (c < 0) { r.err = n; r.truncated = 1; return r; }
        int m = c;
        p++;
        if (m == 0xD9) {                              /* EOI */
            if (seen_sos) { r.ok = 1; r.len = p; } else r.err = p;
            return r;
        }
        if (!jpeg_marker_ok(m)) { r.err = p; return r; }
        int hi = vget(v, p), lo = vget(v, p + 1);
        if (hi < 0 || lo < 0) { r.err = n; r.truncated = 1; return r; }
        uint64_t seglen = (uint64_t)hi << 8 | (uint64_t)lo;
        if (seglen < 2) { r.err = p + 2; return r; }
        if (p + seglen > n) { r.err = n; r.truncated = 1; return r; }
        uint64_t body = p + 2, blen = seglen - 2;

        /* err must be an UPPER bound on where the damage is (gap carving
         * searches split points at or before it): a bad segment body may be
         * damaged anywhere up to its end, so report the segment end. */
        if (m == 0xC4) {
            if (parse_dht(v, body, blen, js) != 0) { r.err = p + seglen; return r; }
        } else if (m == 0xDD) {
            if (blen < 2) { r.err = p + seglen; return r; }
            js->ri = vget(v, body) << 8 | vget(v, body + 1);
        } else if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (js->sof || parse_sof(v, body, blen, m, js) != 0) { r.err = p + seglen; return r; }
        }
        p += seglen;
        if (m != 0xDA) continue;

        /* ---- Start Of Scan ---- */
        if (!js->sof) { r.err = p; return r; }
        seen_sos = 1;
        r.progressed = 1;
        r.weak = js->sof != 1 && js->sof != 3;  /* arithmetic/lossless: marker-level only */

        if (js->sof == 1 || js->sof == 3) {             /* full Huffman decode */
            if (decode_scan(v, &p, body, js) != 0) {
                if (p >= n) { r.err = n; r.truncated = 1; } else r.err = p;
                return r;
            }
            continue;                                 /* p must now be at a marker */
        }

        for (;;) {                                    /* marker-level walk */
            p = vfind_ff(v, p);
            if (p >= n) { r.err = n; r.truncated = 1; return r; }
            int nx = vget(v, p + 1);
            if (nx < 0) { r.err = n; r.truncated = 1; return r; }
            if (nx == 0x00 || (nx >= 0xD0 && nx <= 0xD7)) { p += 2; continue; }
            if (nx == 0xFF) { p += 1; continue; }
            if (nx == 0xD9) { r.ok = 1; r.len = p + 2; return r; }
            if (jpeg_marker_ok(nx)) break;            /* next segment, p at FF */
            r.err = p + 1;
            return r;
        }
    }
}

vres_t validate_jpeg(const view_t *v)
{
    jstate_t js;
    memset(&js, 0, sizeof js);
    vres_t r = jpeg_walk(v, &js);
    for (int i = 0; i < 4; i++) free(js.nz[i]);
    return r;
}

/* ---------- PNG ----------
 * 8-byte signature, then chunks [len][type][data][crc]. Every chunk's CRC is
 * checked, so a wrongly reassembled fragment is detected exactly. */

vres_t validate_png(const view_t *v)
{
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    vres_t r = {0};
    uint64_t n = vlen(v), p = 8;
    int first = 1;

    for (int i = 0; i < 8; i++)
        if (vget(v, (uint64_t)i) != sig[i]) { r.err = (uint64_t)i; return r; }

    for (;;) {
        if (p + 12 > n) { r.err = n; r.truncated = 1; return r; }
        uint8_t t[4];
        for (int k = 0; k < 4; k++) {
            t[k] = (uint8_t)vget(v, p + 4 + (uint64_t)k);
            if (!isalpha(t[k])) { r.err = p; return r; }
        }
        uint32_t len = rd32be(v, p);
        if (len > 0x7FFFFFFFu) { r.err = p; return r; }
        if (first && (memcmp(t, "IHDR", 4) != 0 || len != 13)) { r.err = p; return r; }
        if (p + 12 + len > n) { r.err = n; r.truncated = 1; return r; }
        uint32_t want = rd32be(v, p + 8 + len);
        if (vcrc(v, p + 4, 4 + (uint64_t)len) != want) { r.err = p + 12 + len; return r; }
        r.progressed = 1;   /* a valid IHDR has been seen */
        first = 0;
        p += 12 + (uint64_t)len;
        if (memcmp(t, "IEND", 4) == 0) { r.ok = 1; r.len = p; return r; }
    }
}

/* ---------- GIF ----------
 * Header, logical screen descriptor, optional global colour table, then a
 * sequence of extension blocks (0x21) and images (0x2C) made of length-
 * prefixed sub-blocks, ending with the trailer byte 0x3B. */

static int gif_skip_subblocks(const view_t *v, uint64_t *pp)
{
    uint64_t p = *pp;
    for (;;) {
        int s = vget(v, p);
        if (s < 0) return -1;
        p++;
        if (s == 0) break;
        p += (uint64_t)s;
    }
    *pp = p;
    return 0;
}

vres_t validate_gif(const view_t *v)
{
    vres_t r = {0};
    uint64_t n = vlen(v);
    int images = 0;

    if (vget(v, 0) != 'G' || vget(v, 1) != 'I' || vget(v, 2) != 'F' || vget(v, 3) != '8' ||
        (vget(v, 4) != '7' && vget(v, 4) != '9') || vget(v, 5) != 'a')
        return r;
    if (n < 13) { r.err = n; r.truncated = 1; return r; }
    int packed = vget(v, 10);
    uint64_t p = 13;
    if (packed & 0x80) p += 3u << ((packed & 7) + 1);

    for (;;) {
        int b = vget(v, p);
        if (b < 0) { r.err = n; r.truncated = 1; return r; }
        if (b == 0x3B) {
            if (images) { r.ok = 1; r.len = p + 1; } else r.err = p;
            return r;
        }
        if (b == 0x21) {
            int label = vget(v, p + 1);
            if (label != 0xF9 && label != 0xFE && label != 0x01 && label != 0xFF) {
                r.err = p + 1;
                return r;
            }
            p += 2;
        } else if (b == 0x2C) {
            if (p + 11 > n) { r.err = n; r.truncated = 1; return r; }
            int pk = vget(v, p + 9);
            p += 10;
            if (pk & 0x80) p += 3u << ((pk & 7) + 1);
            int lzw = vget(v, p);
            if (lzw < 2 || lzw > 12) { r.err = p; return r; }
            p++;
            images++;
            r.progressed = 1;
        } else {
            r.err = p;
            return r;
        }
        if (gif_skip_subblocks(v, &p) != 0) { r.err = n; r.truncated = 1; return r; }
    }
}

/* ---------- ZIP (and DOCX/XLSX/PPTX, which are ZIP containers) ----------
 * Walk every local file header, then the central directory, then the
 * End Of Central Directory record, and check that they agree. */

vres_t validate_zip(const view_t *v)
{
    vres_t r = {0};
    uint64_t n = vlen(v), p = 0;
    uint32_t nlocal = 0, ncd = 0;

    while (p + 30 <= n && rd32le(v, p) == 0x04034b50u) {
        uint32_t flags = rd16le(v, p + 6), csize = rd32le(v, p + 18);
        uint32_t fn = rd16le(v, p + 26), ex = rd16le(v, p + 28);
        if ((flags & 0x08) || csize == 0xFFFFFFFFu) { r.err = p; return r; } /* unsupported */
        p += 30 + (uint64_t)fn + ex + csize;
        nlocal++;
    }
    if (nlocal == 0) { r.err = p; return r; }
    if (p > n) { r.err = n; r.truncated = 1; return r; }
    r.progressed = 1;

    uint64_t cd_start = p;
    while (p + 46 <= n && rd32le(v, p) == 0x02014b50u) {
        p += 46 + (uint64_t)rd16le(v, p + 28) + rd16le(v, p + 30) + rd16le(v, p + 32);
        ncd++;
    }
    if (p + 22 > n) { r.err = n; r.truncated = 1; return r; }
    if (rd32le(v, p) != 0x06054b50u) { r.err = p; return r; }
    uint32_t total = rd16le(v, p + 10), cdsize = rd32le(v, p + 12), cdoff = rd32le(v, p + 16);
    uint32_t clen = rd16le(v, p + 20);
    if (total != ncd || ncd != nlocal || cdoff != cd_start || cdsize != p - cd_start) {
        r.err = p;
        return r;
    }
    if (p + 22 + clen > n) { r.err = n; r.truncated = 1; return r; }
    r.ok = 1;
    r.len = p + 22 + clen;
    return r;
}

/* ---------- PDF ----------
 * p[0 .. len) runs from "%PDF-" up to the end of a "%%EOF" footer found by
 * the scanner. Valid if "startxref <N>" precedes the footer and offset N
 * points at a cross-reference table ("xref") or stream ("<n> <g> obj"). */

vres_t validate_pdf(const uint8_t *p, uint64_t len)
{
    vres_t r = {0};
    if (len < 32 || memcmp(p, "%PDF-", 5) != 0 || !isdigit(p[5])) return r;
    r.progressed = 1;

    uint64_t lo = len > 169 ? len - 160 : 9;   /* need 9 bytes before i */
    const uint8_t *sx = NULL;
    for (uint64_t i = len - 5; i >= lo; i--)
        if (memcmp(p + i - 9, "startxref", 9) == 0) { sx = p + i; break; }
    if (!sx) { r.err = len; return r; }

    while (sx < p + len && isspace(*sx)) sx++;
    uint64_t off = 0;
    int digits = 0;
    while (sx < p + len && isdigit(*sx) && digits < 15) { off = off * 10 + (uint64_t)(*sx++ - '0'); digits++; }
    if (!digits || off + 4 > len) { r.err = len; return r; }

    const uint8_t *x = p + off;
    if (memcmp(x, "xref", 4) == 0) { r.ok = 1; r.len = len; return r; }
    /* cross-reference stream: "<num> <gen> obj" */
    uint64_t i = 0;
    while (off + i < len && isdigit(x[i])) i++;
    if (i && off + i + 6 < len && x[i] == ' ') {
        uint64_t j = i + 1;
        while (off + j < len && isdigit(x[j])) j++;
        if (j > i + 1 && memcmp(x + j, " obj", 4) == 0) { r.ok = 1; r.len = len; return r; }
    }
    r.err = len;
    return r;
}
