/* ParaCarve - shared-memory parallel version (OpenMP), Phase 2.
 *
 * Same stages and same stage functions as the sequential baseline
 * (src/seq/main.c); only the division of work differs:
 *
 *   SCAN      domain decomposition: image split into chunks (default 8 MiB),
 *             one automaton pass per chunk with a (maxlen-1)-byte overlap.
 *             A signature belongs to the chunk holding its first byte, so
 *             every signature is found exactly once. Per-chunk match lists
 *             are concatenated in chunk order: globally sorted, no locks.
 *   PAIR      sequential (tiny).
 *   VALIDATE  one task per candidate, dynamic scheduling (cost varies from
 *             microseconds to many milliseconds).
 *   GAP       candidate-level: one task per eligible candidate, started in
 *             decreasing order of expected cost (its contiguous validation
 *             time; LPT heuristic) with dynamic scheduling.
 *             config-level (-g config): candidates one after another, the
 *             (split, gap) configurations of each one shared by all threads;
 *             the winner is the LOWEST valid configuration index, i.e.
 *             exactly the one the sequential search would find.
 *   FILTER    sequential (tiny).
 *   EXTRACT   one task per recovered file (SHA-256 + write), dynamic.
 *   ENTROPY   blocks split statically between threads; histogram reduced.
 *
 * The output (files, offsets, fragments, SHA-256, entropy map) is identical
 * to the sequential version for any number of threads.
 *
 * usage: paracarve-omp -i IMAGE [-o OUTDIR] [-t THREADS] [-s SCHED] [-c CHUNK]
 *                      [-g cand|config] [-C SCAN_CHUNK_MIB] [-L] [-n] [-G] [-b BLOCK] [-q]
 */
#include <getopt.h>
#include <omp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "carve.h"
#include "crc32.h"
#include "pc_util.h"

static void usage(void)
{
    fprintf(stderr,
            "usage: paracarve-omp -i IMAGE [-o OUTDIR] [-t THREADS] [-s static|dynamic|guided]\n"
            "                     [-c CHUNK] [-g cand|config] [-C SCAN_CHUNK_MIB] [-L] [-n] [-G] [-b BLOCK] [-q]\n"
            "  -t THREADS   number of OpenMP threads (default: OMP_NUM_THREADS / all cores)\n"
            "  -s SCHED     schedule for validate / gap / extract loops (default dynamic)\n"
            "  -c CHUNK     chunk size for that schedule (default 1; 0 = OpenMP default)\n"
            "  -g MODE      gap carving: cand = one task per candidate (default),\n"
            "               config = configurations of each candidate split across threads\n"
            "  -C MIB       scan chunk size in MiB (default 8)\n"
            "  -L           gap carving in image order (disable largest-first ordering)\n"
            "  -n -G -b -q  as in paracarve-seq\n");
    exit(2);
}

typedef struct {
    uint64_t k;        /* configuration index found         */
    uint64_t len, l1, f2;
} gapwin_t;

/* Config-level parallel gap carving for one candidate (call from inside a
 * parallel region, by all threads). Deterministic: the result is the
 * lowest valid configuration index, as in the sequential search. */
static void gapcarve_cfgpar(const image_t *img, const carve_opts_t *o, cand_t *c, uint64_t *work)
{
    static uint64_t nk, emax, best;
    static gapwin_t win;
    uint64_t my_work = 0;

#pragma omp single
    {
        emax = 0;
        nk = gap_space(img, o, c, &emax);
        best = UINT64_MAX;
    }   /* implicit barrier: everyone sees nk, emax, best */

#pragma omp for schedule(dynamic, 8)
    for (uint64_t k = 0; k < nk; k++) {
        uint64_t b;
#pragma omp atomic read
        b = best;
        if (k > b) continue;                   /* a smaller index already won */
        vres_t r;
        uint64_t l1, f2;
        int t = gap_try(img, o, c, emax, k, &r, &l1, &f2);
        if (t >= 0) my_work++;
        if (t == 1) {
#pragma omp critical(pc_gapwin)
            if (k < best) {
#pragma omp atomic write
                best = k;
                win = (gapwin_t){k, r.len, l1, f2};
            }
        }
    }   /* implicit barrier */

#pragma omp atomic
    *work += my_work;

#pragma omp single
    {
        /* configs = what the sequential search would have tried */
        uint64_t last = best == UINT64_MAX ? (nk ? nk - 1 : 0) : best;
        uint32_t cnt = 0;
        for (uint64_t k = 0; nk && k <= last; k++) {
            uint64_t i = k / o->max_gap, g = k % o->max_gap + 1, e = emax - i * o->block;
            if (e - c->start < FT[c->type].maxsize && e + g * o->block < img->size) cnt++;
        }
        c->configs = cnt;
        if (best != UINT64_MAX) gap_accept(c, win.len, win.l1, win.f2);
    }
}

typedef struct {
    size_t idx;
    double cost;
} costidx_t;

static int by_cost_desc(const void *a, const void *b)
{
    const costidx_t *x = a, *y = b;
    if (x->cost != y->cost) return x->cost < y->cost ? 1 : -1;
    return (x->idx > y->idx) - (x->idx < y->idx);
}

int main(int argc, char **argv)
{
    const char *in = NULL, *outdir = "out", *sched_name = "dynamic", *gapmode = "cand";
    int quiet = 0, threads = 0, chunk = 1, lpt = 1;
    uint64_t scan_chunk = 8ull << 20;
    carve_opts_t opt;
    carve_opts_default(&opt);

    int ch;
    while ((ch = getopt(argc, argv, "i:o:t:s:c:g:C:LnGb:qh")) != -1) {
        switch (ch) {
        case 'i': in = optarg; break;
        case 'o': outdir = optarg; break;
        case 't': threads = atoi(optarg); break;
        case 's': sched_name = optarg; break;
        case 'c': chunk = atoi(optarg); break;
        case 'g': gapmode = optarg; break;
        case 'C': scan_chunk = strtoull(optarg, NULL, 10) << 20; break;
        case 'L': lpt = 0; break;
        case 'n': opt.write_files = 0; break;
        case 'G': opt.gap_carving = 0; break;
        case 'b': opt.block = strtoull(optarg, NULL, 10); break;
        case 'q': quiet = 1; break;
        default: usage();
        }
    }
    if (!in || opt.block < 512 || scan_chunk == 0) usage();
    int cfg_mode = strcmp(gapmode, "config") == 0;
    if (!cfg_mode && strcmp(gapmode, "cand") != 0) usage();

    omp_sched_t kind;
    if (strcmp(sched_name, "static") == 0) kind = omp_sched_static;
    else if (strcmp(sched_name, "dynamic") == 0) kind = omp_sched_dynamic;
    else if (strcmp(sched_name, "guided") == 0) kind = omp_sched_guided;
    else usage();
    omp_set_schedule(kind, chunk);              /* used by schedule(runtime) loops */
    if (threads > 0) omp_set_num_threads(threads);
    int nthreads = omp_get_max_threads();

    run_summary_t S;
    memset(&S, 0, sizeof S);
    S.image_path = in;
    S.version = "omp";
    S.workers = nthreads;
    S.block = opt.block;

    double T0 = pc_now(), t;
    crc32_init();                                /* tables built before any thread starts */

    if (pc_mkdir_p(outdir) != 0) pc_die("cannot create %s", outdir);
    if (opt.write_files) {
        char d[4096];
        for (int k = 0; k < FT_COUNT; k++) {
            snprintf(d, sizeof d, "%s/%s", outdir, FT[k].ext);
            if (pc_mkdir_p(d) != 0) pc_die("cannot create %s", d);
        }
    }

    /* 0. map */
    t = pc_now();
    image_t img;
    if (image_open(&img, in) != 0) pc_die("cannot open image %s", in);
    S.image_size = img.size;
    S.t.map = pc_now() - t;

    /* 1. automaton (built once, then shared read-only) */
    t = pc_now();
    static aho_t ac;
    if (ac_build_signatures(&ac) != 0) pc_die("automaton build failed");
    S.t.build = pc_now() - t;

    /* 2. SCAN: chunked, static schedule (uniform cost per byte) */
    t = pc_now();
    size_t nchunks = (size_t)((img.size + scan_chunk - 1) / scan_chunk);
    matchvec_t *part = pc_xcalloc(nchunks, sizeof *part);
#pragma omp parallel for schedule(static)
    for (size_t k = 0; k < nchunks; k++) {
        uint64_t b = (uint64_t)k * scan_chunk;
        uint64_t e = b + scan_chunk < img.size ? b + scan_chunk : img.size;
        scan_range(&ac, img.data, img.size, b, e, &part[k]);
    }
    matchvec_t m = {0};
    for (size_t k = 0; k < nchunks; k++) {      /* ordered concatenation */
        for (size_t j = 0; j < part[k].n; j++) matchvec_push(&m, part[k].v[j].off, part[k].v[j].pat);
        matchvec_free(&part[k]);
    }
    free(part);
    S.nmatches = m.n;
    S.t.scan = pc_now() - t;

    /* 3. PAIR (sequential) */
    t = pc_now();
    candvec_t cands = {0};
    u64vec_t pdf_footers = {0};
    make_candidates(&m, &cands, &pdf_footers);
    S.ncand = cands.n;
    S.t.pair = pc_now() - t;

    /* 4. VALIDATE: one task per candidate; remember each one's cost */
    t = pc_now();
    double *vcost = pc_xcalloc(cands.n, sizeof *vcost);
#pragma omp parallel for schedule(runtime)
    for (size_t i = 0; i < cands.n; i++) {
        double t1 = omp_get_wtime();
        validate_candidate(&img, &pdf_footers, &cands.v[i]);
        vcost[i] = omp_get_wtime() - t1;
    }
    S.t.validate = pc_now() - t;

    /* 5. GAP CARVING */
    t = pc_now();
    uint64_t gap_work = 0;   /* configurations actually evaluated (incl. speculative) */
    if (opt.gap_carving) {
        /* eligible candidates, most expensive first (LPT) */
        size_t ne = 0;
        costidx_t *el = pc_xmalloc((cands.n + 1) * sizeof *el);
        for (size_t i = 0; i < cands.n; i++) {
            uint64_t emax;
            if (gap_space(&img, &opt, &cands.v[i], &emax) > 0) el[ne++] = (costidx_t){i, vcost[i]};
        }
        if (lpt) qsort(el, ne, sizeof *el, by_cost_desc);

        if (!cfg_mode) {
#pragma omp parallel for schedule(runtime) reduction(+ : gap_work)
            for (size_t j = 0; j < ne; j++) {
                cand_t *c = &cands.v[el[j].idx];
                gapcarve_candidate(&img, &opt, c);
                gap_work += c->configs;
            }
        } else {
#pragma omp parallel
            for (size_t j = 0; j < ne; j++) gapcarve_cfgpar(&img, &opt, &cands.v[el[j].idx], &gap_work);
        }
        free(el);
    }
    for (size_t i = 0; i < cands.n; i++) S.gap_configs += cands.v[i].configs;
    S.t.gap = pc_now() - t;
    free(vcost);

    /* 6. FILTER (sequential) */
    t = pc_now();
    S.nnested = filter_nested(&cands);
    S.t.filter = pc_now() - t;

    /* 7. EXTRACT: SHA-256 (+ write) per file */
    t = pc_now();
    uint64_t rec = 0;
    size_t ncontig = 0, nfrag = 0;
#pragma omp parallel for schedule(runtime) reduction(+ : rec, ncontig, nfrag)
    for (size_t i = 0; i < cands.n; i++) {
        cand_t *c = &cands.v[i];
        rec += extract_candidate(&img, c, outdir, opt.write_files);
        if (c->status == ST_CONTIG) ncontig++;
        if (c->status == ST_FRAG) nfrag++;
    }
    S.recovered_bytes = rec;
    S.ncontig = ncontig;
    S.nfrag = nfrag;
    S.t.extract = pc_now() - t;

    /* 8. ENTROPY: static block ranges, per-thread histogram, reduced */
    t = pc_now();
    uint64_t nblocks = (img.size + opt.block - 1) / opt.block;
    uint8_t *emap = pc_xmalloc((size_t)nblocks);
#pragma omp parallel
    {
        int id = omp_get_thread_num(), nt = omp_get_num_threads();
        uint64_t bb = nblocks * (uint64_t)id / (uint64_t)nt;
        uint64_t eb = nblocks * (uint64_t)(id + 1) / (uint64_t)nt;
        uint64_t h[8] = {0};
        if (eb > bb) entropy_range(img.data, img.size, opt.block, bb, eb, emap, h);
        for (int k = 0; k < 8; k++) {
#pragma omp atomic
            S.ent_hist[k] += h[k];
        }
    }
    char path[4096];
    snprintf(path, sizeof path, "%s/entropy.bin", outdir);
    FILE *ef = fopen(path, "wb");
    if (ef) { fwrite(emap, 1, (size_t)nblocks, ef); fclose(ef); }
    S.t.entropy = pc_now() - t;

    /* 9. REPORT */
    t = pc_now();
    snprintf(path, sizeof path, "%s/report.json", outdir);
    S.t.total = pc_now() - T0;
    if (write_report_json(path, &S, &cands) != 0) pc_die("cannot write %s", path);
    S.t.report = pc_now() - t;
    S.t.total = pc_now() - T0;
    write_report_json(path, &S, &cands);

    if (!quiet) {
        printf("ParaCarve (OpenMP, %d threads, %s/%d, gap=%s) - %s, %.1f MiB\n", nthreads, sched_name,
               chunk, gapmode, in, (double)img.size / (1 << 20));
        printf("  signature hits : %zu   candidates: %zu\n", S.nmatches, S.ncand);
        printf("  recovered      : %zu contiguous + %zu fragmented (%zu nested dropped)\n", S.ncontig,
               S.nfrag, S.nnested);
        printf("  gap configs    : %llu (evaluated incl. speculative: %llu)\n",
               (unsigned long long)S.gap_configs, (unsigned long long)gap_work);
        printf("  time (s)       : scan %.3f | validate %.3f | gap %.3f | extract %.3f | "
               "entropy %.3f | total %.3f\n",
               S.t.scan, S.t.validate, S.t.gap, S.t.extract, S.t.entropy, S.t.total);
        printf("  report         : %s\n", path);
    }
    print_timing_line(stdout, &S);
    printf("PC_GAPWORK %llu\n", (unsigned long long)gap_work);

    free(emap);
    free(cands.v);
    u64vec_free(&pdf_footers);
    matchvec_free(&m);
    image_close(&img);
    return 0;
}
