/* ParaCarve - distributed-memory version (MPI) and hybrid version (MPI + OpenMP).
 *
 * The same source builds two programs:
 *   paracarve-mpi     mpicc            one thread per process
 *   paracarve-hybrid  mpicc -fopenmp   OpenMP threads inside every process
 *
 * Every process maps the image read-only (on several machines each machine
 * holds its own copy of the image at the same path). Work is divided as:
 *
 *   SCAN      Domain decomposition: process r scans bytes [r*N/P, (r+1)*N/P)
 *             (hybrid: split further into 8 MiB chunks for its threads), using
 *             the first-byte ownership rule. Match lists are exchanged with
 *             MPI_Allgatherv, concatenated in rank order (= globally sorted),
 *             and every process builds the same candidate list.
 *   VALIDATE  Master-worker task farm with dynamic self-scheduling: rank 0
 *   GAP       runs a small dispatcher thread that hands out task numbers on
 *   EXTRACT   request (MPI_Send/MPI_Recv); every process - rank 0 included -
 *             works on the tasks it gets. Gap-carving tasks are numbered most
 *             expensive first (LPT). Results are merged with one
 *             MPI_Allreduce(MPI_BOR) per stage: each task is done by exactly
 *             one process and the other processes contribute zeros.
 *   FILTER    every process (cheap, deterministic).
 *   ENTROPY   block decomposition; map and histogram reduced to rank 0.
 *   REPORT    rank 0.
 *
 * Output is identical to the sequential version for any number of processes
 * and threads. With -s static the task stages use a fixed block split of the
 * tasks instead of the task farm (for the load-balancing study).
 *
 * usage: mpirun -np P paracarve-mpi -i IMAGE [-o OUTDIR] [-s dynamic|static]
 *                   [-B VALIDATE_BATCH] [-n] [-G] [-b BLOCK] [-q]
 *        (hybrid: OMP_NUM_THREADS=T mpirun -np P paracarve-hybrid ...)
 */
#include <mpi.h>
#include <getopt.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _OPENMP
#include <omp.h>
#endif

#include "carve.h"
#include "crc32.h"
#include "pc_util.h"

static int g_rank, g_size, g_threads = 1;

/* ------------------------------------------------------------------ */
/* communication accounting (measured on every rank, reported by rank 0) */

static double g_comm_time;
static uint64_t g_comm_bytes;

#define COMM(bytes, call)                     \
    do {                                      \
        double t0_ = MPI_Wtime();             \
        call;                                 \
        g_comm_time += MPI_Wtime() - t0_;     \
        if (g_size > 1) g_comm_bytes += (uint64_t)(bytes); \
    } while (0)

/* ------------------------------------------------------------------ */
/* task farm                                                            */

enum { TAG_REQ = 100, TAG_TASK = 200 };

static atomic_long g_next;        /* rank 0: next task index         */
static long g_ntasks;             /* tasks in the current stage      */
static int g_batch;               /* task numbers handed out at once */
static int g_phase;               /* tag offset per stage            */
static int g_done;                /* worker rank: stage finished     */
static int g_static;              /* -s static: no task farm         */

/* Rank 0 dispatcher thread: answers task requests from the other ranks
 * until every one of them has been told that the stage is finished. It is
 * the only thread of rank 0 that calls MPI during a task stage. */
static void *dispatcher(void *arg)
{
    (void)arg;
    int remaining = g_size - 1;
    struct timespec nap = {0, 20000}; /* 20 us between polls: ~0 % CPU */
    while (remaining > 0) {
        int flag = 0;
        MPI_Status st;
        MPI_Iprobe(MPI_ANY_SOURCE, TAG_REQ + g_phase, MPI_COMM_WORLD, &flag, &st);
        if (!flag) { nanosleep(&nap, NULL); continue; }
        int dummy;
        MPI_Recv(&dummy, 1, MPI_INT, st.MPI_SOURCE, TAG_REQ + g_phase, MPI_COMM_WORLD, MPI_STATUS_IGNORE);
        long range[2];
        long s = atomic_fetch_add(&g_next, (long)g_batch);
        if (s >= g_ntasks) {
            range[0] = range[1] = -1;
            remaining--;
        } else {
            range[0] = s;
            range[1] = s + g_batch < g_ntasks ? s + g_batch : g_ntasks;
        }
        MPI_Send(range, 2, MPI_LONG, st.MPI_SOURCE, TAG_TASK + g_phase, MPI_COMM_WORLD);
        g_comm_bytes += sizeof range + sizeof dummy;
    }
    return NULL;
}

/* Get the next range of task numbers [*s, *e). Returns 0 when none left.
 * Thread-safe within a process (hybrid): MPI is only called inside a
 * critical section, so at most one thread per process uses MPI. */
static int get_task(long *s, long *e)
{
    if (g_rank == 0) {
        long x = atomic_fetch_add(&g_next, (long)g_batch);
        if (x >= g_ntasks) return 0;
        *s = x;
        *e = x + g_batch < g_ntasks ? x + g_batch : g_ntasks;
        return 1;
    }
    int ok = 0;
#ifdef _OPENMP
#pragma omp critical(pc_mpi)
#endif
    {
        if (!g_done) {
            long range[2];
            int dummy = 0;
            double t0 = MPI_Wtime();
            MPI_Send(&dummy, 1, MPI_INT, 0, TAG_REQ + g_phase, MPI_COMM_WORLD);
            MPI_Recv(range, 2, MPI_LONG, 0, TAG_TASK + g_phase, MPI_COMM_WORLD, MPI_STATUS_IGNORE);
            g_comm_time += MPI_Wtime() - t0;
            g_comm_bytes += sizeof range + sizeof dummy;
            if (range[0] < 0) {
                g_done = 1;
            } else {
                *s = range[0];
                *e = range[1];
                ok = 1;
            }
        }
    }
    return ok;
}

typedef void (*task_fn)(long idx, void *ctx);

/* Run tasks 0..ntasks-1 over all processes (and threads). */
static void run_stage(long ntasks, int batch, task_fn fn, void *ctx)
{
    if (g_static || g_size == 1) {
        long b = ntasks * g_rank / g_size, e = ntasks * (g_rank + 1) / g_size;
#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic, 1)
#endif
        for (long i = b; i < e; i++) fn(i, ctx);
        return;
    }
    g_phase++;
    g_ntasks = ntasks;
    g_batch = batch;
    g_done = 0;
    atomic_store(&g_next, 0);
    pthread_t th;
    if (g_rank == 0) pthread_create(&th, NULL, dispatcher, NULL);
#ifdef _OPENMP
#pragma omp parallel
#endif
    {
        long s, e;
        while (get_task(&s, &e))
            for (long i = s; i < e; i++) fn(i, ctx);
    }
    if (g_rank == 0) pthread_join(th, NULL);
}

static void allreduce_bor(void *buf, size_t bytes)
{
    /* in chunks so that the count always fits in an int */
    uint8_t *p = buf;
    const size_t CH = (size_t)1 << 30;
    for (size_t off = 0; off < bytes; off += CH) {
        size_t n = bytes - off < CH ? bytes - off : CH;
        COMM(n, MPI_Allreduce(MPI_IN_PLACE, p + off, (int)n, MPI_BYTE, MPI_BOR, MPI_COMM_WORLD));
    }
}

/* ------------------------------------------------------------------ */
/* stage task bodies                                                    */

typedef struct {
    const image_t *img;
    const u64vec_t *footers;
    const carve_opts_t *opt;
    candvec_t *cands;
    double *vcost;
    const size_t *order;   /* gap / extract: index lists */
    const char *outdir;
} ctx_t;

static void task_validate(long i, void *p)
{
    ctx_t *x = p;
    double t0 = MPI_Wtime();
    validate_candidate(x->img, x->footers, &x->cands->v[i]);
    x->vcost[i] = MPI_Wtime() - t0;
}

typedef struct {
    uint64_t len, l1, f2;
    uint32_t configs;
    uint32_t found;
} gapres_t;

static gapres_t *g_gapres;

static void task_gap(long j, void *p)
{
    ctx_t *x = p;
    size_t i = x->order[j];
    cand_t c = x->cands->v[i];        /* private copy: shared list is read-only here */
    gapcarve_candidate(x->img, x->opt, &c);
    gapres_t *r = &g_gapres[j];
    r->configs = c.configs;
    if (c.status == ST_FRAG) {
        r->found = 1;
        r->len = c.len;
        r->l1 = c.f1_len;
        r->f2 = c.f2_off;
    }
}

static uint8_t (*g_sha)[32];

static void task_extract(long j, void *p)
{
    ctx_t *x = p;
    cand_t c = x->cands->v[x->order[j]];
    extract_candidate(x->img, &c, x->outdir, x->opt->write_files);
    memcpy(g_sha[j], c.sha, 32);
}

/* ------------------------------------------------------------------ */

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

static void usage(void)
{
    if (g_rank == 0)
        fprintf(stderr,
                "usage: mpirun -np P paracarve-mpi -i IMAGE [-o OUTDIR] [-s dynamic|static]\n"
                "                    [-B VALIDATE_BATCH] [-n] [-G] [-b BLOCK] [-q]\n"
                "  -s MODE   task stages: dynamic master-worker task farm (default) or static blocks\n"
                "  -B N      validation tasks handed out per request (default 16)\n"
                "  -n -G -b -q  as in paracarve-seq\n"
                "  hybrid: set OMP_NUM_THREADS for the threads per process\n");
    MPI_Finalize();
    exit(2);
}

int main(int argc, char **argv)
{
    int provided;
    MPI_Init_thread(&argc, &argv, MPI_THREAD_SERIALIZED, &provided);
    MPI_Comm_rank(MPI_COMM_WORLD, &g_rank);
    MPI_Comm_size(MPI_COMM_WORLD, &g_size);
    if (provided < MPI_THREAD_SERIALIZED) {
        if (g_rank == 0) fprintf(stderr, "paracarve: MPI library lacks MPI_THREAD_SERIALIZED support\n");
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
#ifdef _OPENMP
    g_threads = omp_get_max_threads();
    const char *version = "hybrid";
#else
    const char *version = "mpi";
#endif

    const char *in = NULL, *outdir = "out";
    int quiet = 0, vbatch = 16;
    carve_opts_t opt;
    carve_opts_default(&opt);
    int ch;
    while ((ch = getopt(argc, argv, "i:o:s:B:nGb:qh")) != -1) {
        switch (ch) {
        case 'i': in = optarg; break;
        case 'o': outdir = optarg; break;
        case 's':
            if (strcmp(optarg, "static") == 0) g_static = 1;
            else if (strcmp(optarg, "dynamic") != 0) usage();
            break;
        case 'B': vbatch = atoi(optarg); break;
        case 'n': opt.write_files = 0; break;
        case 'G': opt.gap_carving = 0; break;
        case 'b': opt.block = strtoull(optarg, NULL, 10); break;
        case 'q': quiet = 1; break;
        default: usage();
        }
    }
    if (!in || opt.block < 512 || vbatch < 1) usage();

    run_summary_t S;
    memset(&S, 0, sizeof S);
    S.image_path = in;
    S.version = version;
    S.workers = g_size;
    S.block = opt.block;

    MPI_Barrier(MPI_COMM_WORLD);
    double T0 = MPI_Wtime(), t;
    crc32_init();

    if (pc_mkdir_p(outdir) != 0) pc_die("cannot create %s", outdir);
    if (opt.write_files) {
        char d[4096];
        for (int k = 0; k < FT_COUNT; k++) {
            snprintf(d, sizeof d, "%s/%s", outdir, FT[k].ext);
            if (pc_mkdir_p(d) != 0) pc_die("cannot create %s", d);
        }
    }

    /* 0. map (every process: local copy of the image) */
    t = MPI_Wtime();
    image_t img;
    if (image_open(&img, in) != 0) {
        fprintf(stderr, "paracarve: rank %d cannot open image %s\n", g_rank, in);
        MPI_Abort(MPI_COMM_WORLD, 1);
    }
    S.image_size = img.size;
    S.t.map = MPI_Wtime() - t;

    /* 1. automaton */
    t = MPI_Wtime();
    static aho_t ac;
    if (ac_build_signatures(&ac) != 0) pc_die("automaton build failed");
    S.t.build = MPI_Wtime() - t;

    /* 2. SCAN: my byte range, then exchange matches */
    t = MPI_Wtime();
    uint64_t rb = img.size * (uint64_t)g_rank / (uint64_t)g_size;
    uint64_t re = img.size * (uint64_t)(g_rank + 1) / (uint64_t)g_size;
    matchvec_t mine = {0};
#ifdef _OPENMP
    {
        const uint64_t CH = 8ull << 20;
        size_t nch = re > rb ? (size_t)((re - rb + CH - 1) / CH) : 0;
        matchvec_t *part = pc_xcalloc(nch + 1, sizeof *part);
#pragma omp parallel for schedule(static)
        for (size_t k = 0; k < nch; k++) {
            uint64_t b = rb + (uint64_t)k * CH, e = b + CH < re ? b + CH : re;
            scan_range(&ac, img.data, img.size, b, e, &part[k]);
        }
        for (size_t k = 0; k < nch; k++) {
            for (size_t j = 0; j < part[k].n; j++) matchvec_push(&mine, part[k].v[j].off, part[k].v[j].pat);
            matchvec_free(&part[k]);
        }
        free(part);
    }
#else
    if (re > rb) scan_range(&ac, img.data, img.size, rb, re, &mine);
#endif
    int mybytes = (int)(mine.n * sizeof(match_t));
    int *cnt = pc_xmalloc((size_t)g_size * sizeof *cnt), *dsp = pc_xmalloc((size_t)g_size * sizeof *dsp);
    COMM(sizeof(int) * (size_t)g_size, MPI_Allgather(&mybytes, 1, MPI_INT, cnt, 1, MPI_INT, MPI_COMM_WORLD));
    long total = 0;
    for (int r = 0; r < g_size; r++) { dsp[r] = (int)total; total += cnt[r]; }
    matchvec_t m = {0};
    m.n = m.cap = (size_t)total / sizeof(match_t);
    m.v = pc_xmalloc((size_t)total + 1);
    COMM((size_t)total, MPI_Allgatherv(mine.v, mybytes, MPI_BYTE, m.v, cnt, dsp, MPI_BYTE, MPI_COMM_WORLD));
    matchvec_free(&mine);
    S.nmatches = m.n;
    S.t.scan = MPI_Wtime() - t;

    /* 3. PAIR (every process, identical result) */
    t = MPI_Wtime();
    candvec_t cands = {0};
    u64vec_t pdf_footers = {0};
    make_candidates(&m, &cands, &pdf_footers);
    S.ncand = cands.n;
    S.t.pair = MPI_Wtime() - t;

    ctx_t X = {&img, &pdf_footers, &opt, &cands, NULL, NULL, outdir};

    /* 4. VALIDATE: task farm, then merge */
    t = MPI_Wtime();
    X.vcost = pc_xcalloc(cands.n + 1, sizeof(double));
    run_stage((long)cands.n, vbatch, task_validate, &X);
    allreduce_bor(cands.v, cands.n * sizeof(cand_t));
    COMM(cands.n * sizeof(double),
         MPI_Allreduce(MPI_IN_PLACE, X.vcost, (int)cands.n, MPI_DOUBLE, MPI_SUM, MPI_COMM_WORLD));
    S.t.validate = MPI_Wtime() - t;

    /* 5. GAP CARVING: eligible candidates, most expensive first */
    t = MPI_Wtime();
    if (opt.gap_carving) {
        size_t ne = 0;
        costidx_t *el = pc_xmalloc((cands.n + 1) * sizeof *el);
        for (size_t i = 0; i < cands.n; i++) {
            uint64_t emax;
            if (gap_space(&img, &opt, &cands.v[i], &emax) > 0) el[ne++] = (costidx_t){i, X.vcost[i]};
        }
        qsort(el, ne, sizeof *el, by_cost_desc);
        size_t *order = pc_xmalloc((ne + 1) * sizeof *order);
        for (size_t j = 0; j < ne; j++) order[j] = el[j].idx;
        free(el);
        g_gapres = pc_xcalloc(ne + 1, sizeof *g_gapres);
        X.order = order;
        run_stage((long)ne, 1, task_gap, &X);
        allreduce_bor(g_gapres, ne * sizeof *g_gapres);
        for (size_t j = 0; j < ne; j++) {
            cand_t *c = &cands.v[order[j]];
            c->configs = g_gapres[j].configs;
            if (g_gapres[j].found) gap_accept(c, g_gapres[j].len, g_gapres[j].l1, g_gapres[j].f2);
        }
        free(g_gapres);
        free(order);
        X.order = NULL;
    }
    for (size_t i = 0; i < cands.n; i++) S.gap_configs += cands.v[i].configs;
    S.t.gap = MPI_Wtime() - t;

    /* 6. FILTER (every process) */
    t = MPI_Wtime();
    S.nnested = filter_nested(&cands);
    S.t.filter = MPI_Wtime() - t;

    /* 7. EXTRACT: task farm over recovered files, SHA-256 merged */
    t = MPI_Wtime();
    size_t nr = 0;
    size_t *rec = pc_xmalloc((cands.n + 1) * sizeof *rec);
    for (size_t i = 0; i < cands.n; i++) {
        cand_t *c = &cands.v[i];
        if (c->status == ST_CONTIG || c->status == ST_FRAG) {
            rec[nr++] = i;
            S.recovered_bytes += c->len;
            if (c->status == ST_CONTIG) S.ncontig++; else S.nfrag++;
        }
    }
    g_sha = pc_xcalloc(nr + 1, 32);
    X.order = rec;
    run_stage((long)nr, 4, task_extract, &X);
    allreduce_bor(g_sha, nr * 32);
    for (size_t j = 0; j < nr; j++) memcpy(cands.v[rec[j]].sha, g_sha[j], 32);
    free(g_sha);
    free(rec);
    S.t.extract = MPI_Wtime() - t;

    /* 8. ENTROPY: block decomposition, reduced to rank 0 */
    t = MPI_Wtime();
    uint64_t nblocks = (img.size + opt.block - 1) / opt.block;
    uint8_t *emap = pc_xcalloc((size_t)nblocks + 1, 1);
    uint64_t bb = nblocks * (uint64_t)g_rank / (uint64_t)g_size;
    uint64_t eb = nblocks * (uint64_t)(g_rank + 1) / (uint64_t)g_size;
    uint64_t hist[8] = {0};
#ifdef _OPENMP
#pragma omp parallel
    {
        int id = omp_get_thread_num(), nt = omp_get_num_threads();
        uint64_t b = bb + (eb - bb) * (uint64_t)id / (uint64_t)nt;
        uint64_t e = bb + (eb - bb) * (uint64_t)(id + 1) / (uint64_t)nt;
        uint64_t h[8] = {0};
        if (e > b) entropy_range(img.data, img.size, opt.block, b, e, emap, h);
        for (int k = 0; k < 8; k++) {
#pragma omp atomic
            hist[k] += h[k];
        }
    }
#else
    if (eb > bb) entropy_range(img.data, img.size, opt.block, bb, eb, emap, hist);
#endif
    {
        const size_t CH = (size_t)1 << 30;
        for (size_t off = 0; off < nblocks; off += CH) {
            size_t n = nblocks - off < CH ? nblocks - off : CH;
            COMM(n, MPI_Reduce(g_rank == 0 ? MPI_IN_PLACE : emap + off, emap + off, (int)n, MPI_BYTE,
                               MPI_BOR, 0, MPI_COMM_WORLD));
        }
    }
    COMM(sizeof hist, MPI_Reduce(g_rank == 0 ? MPI_IN_PLACE : hist, hist, 8, MPI_UINT64_T, MPI_SUM, 0,
                                 MPI_COMM_WORLD));
    memcpy(S.ent_hist, hist, sizeof hist);
    char path[4096];
    if (g_rank == 0) {
        snprintf(path, sizeof path, "%s/entropy.bin", outdir);
        FILE *ef = fopen(path, "wb");
        if (ef) { fwrite(emap, 1, (size_t)nblocks, ef); fclose(ef); }
    }
    S.t.entropy = MPI_Wtime() - t;

    /* 9. REPORT (rank 0) */
    t = MPI_Wtime();
    double comm_max = 0, comm_sum = 0;
    uint64_t bytes_sum = 0;
    MPI_Reduce(&g_comm_time, &comm_max, 1, MPI_DOUBLE, MPI_MAX, 0, MPI_COMM_WORLD);
    MPI_Reduce(&g_comm_time, &comm_sum, 1, MPI_DOUBLE, MPI_SUM, 0, MPI_COMM_WORLD);
    MPI_Reduce(&g_comm_bytes, &bytes_sum, 1, MPI_UINT64_T, MPI_SUM, 0, MPI_COMM_WORLD);
    if (g_rank == 0) {
        snprintf(path, sizeof path, "%s/report.json", outdir);
        S.t.total = MPI_Wtime() - T0;
        if (write_report_json(path, &S, &cands) != 0) pc_die("cannot write %s", path);
        S.t.report = MPI_Wtime() - t;
        S.t.total = MPI_Wtime() - T0;
        write_report_json(path, &S, &cands);
        if (!quiet) {
            printf("ParaCarve (%s, %d processes x %d threads, %s) - %s, %.1f MiB\n", version, g_size,
                   g_threads, g_static ? "static" : "task farm", in, (double)img.size / (1 << 20));
            printf("  signature hits : %zu   candidates: %zu\n", S.nmatches, S.ncand);
            printf("  recovered      : %zu contiguous + %zu fragmented (%zu nested dropped)\n", S.ncontig,
                   S.nfrag, S.nnested);
            printf("  gap configs    : %llu\n", (unsigned long long)S.gap_configs);
            printf("  time (s)       : scan %.3f | validate %.3f | gap %.3f | extract %.3f | "
                   "entropy %.3f | total %.3f\n",
                   S.t.scan, S.t.validate, S.t.gap, S.t.extract, S.t.entropy, S.t.total);
            printf("  communication  : %.3f s (max over processes), %.1f KiB in total\n", comm_max,
                   (double)bytes_sum / 1024.0);
            printf("  report         : %s\n", path);
        }
        S.workers = g_size;
        print_timing_line(stdout, &S);
        printf("PC_MPI {\"procs\": %d, \"threads\": %d, \"comm_max\": %.6f, \"comm_sum\": %.6f, "
               "\"comm_bytes\": %llu, \"mode\": \"%s\"}\n",
               g_size, g_threads, comm_max, comm_sum, (unsigned long long)bytes_sum,
               g_static ? "static" : "dynamic");
        fflush(stdout);
    }

    free(emap);
    free(X.vcost);
    free(cnt);
    free(dsp);
    free(cands.v);
    u64vec_t *pf = &pdf_footers;
    u64vec_free(pf);
    matchvec_free(&m);
    image_close(&img);
    MPI_Finalize();
    return 0;
}
