/* ParaCarve - sequential baseline (Phase 1).
 *
 * Runs every carving stage one after another on a single core and times
 * each stage. This is the correctness reference and the T_seq used for
 * speedup S = T_seq / T_par in later phases.
 *
 * usage: paracarve-seq -i IMAGE [-o OUTDIR] [-n] [-G] [-b BLOCK] [-q] [-P CSV]
 */
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "carve.h"
#include "crc32.h"
#include "pc_util.h"

static void usage(void)
{
    fprintf(stderr,
            "usage: paracarve-seq -i IMAGE [-o OUTDIR] [-n] [-G] [-b BLOCK] [-q] [-P CSV]\n"
            "  -i IMAGE   raw disk image (dd format)\n"
            "  -o OUTDIR  output directory (default: out)\n"
            "  -n         do not write recovered files (hash and report only)\n"
            "  -G         disable bifragment gap carving\n"
            "  -b BLOCK   block size in bytes (default 4096)\n"
            "  -q         quiet (only the PC_TIMING line)\n"
            "  -P CSV     write per-candidate validate/gap times (load-balance study)\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *in = NULL, *outdir = "out", *prof = NULL;
    int quiet = 0;
    carve_opts_t opt;
    carve_opts_default(&opt);

    int ch;
    while ((ch = getopt(argc, argv, "i:o:nGb:qP:h")) != -1) {
        switch (ch) {
        case 'i': in = optarg; break;
        case 'o': outdir = optarg; break;
        case 'n': opt.write_files = 0; break;
        case 'G': opt.gap_carving = 0; break;
        case 'b': opt.block = strtoull(optarg, NULL, 10); break;
        case 'q': quiet = 1; break;
        case 'P': prof = optarg; break;
        default: usage();
        }
    }
    if (!in || opt.block < 512) usage();

    run_summary_t S;
    memset(&S, 0, sizeof S);
    S.image_path = in;
    S.version = "seq";
    S.workers = 1;
    S.block = opt.block;

    double T0 = pc_now(), t;
    crc32_init();

    /* Output directories. */
    if (pc_mkdir_p(outdir) != 0) pc_die("cannot create %s", outdir);
    if (opt.write_files) {
        char d[4096];
        for (int k = 0; k < FT_COUNT; k++) {
            snprintf(d, sizeof d, "%s/%s", outdir, FT[k].ext);
            if (pc_mkdir_p(d) != 0) pc_die("cannot create %s", d);
        }
    }

    /* 0. map the image */
    t = pc_now();
    image_t img;
    if (image_open(&img, in) != 0) pc_die("cannot open image %s", in);
    S.image_size = img.size;
    S.t.map = pc_now() - t;

    /* 1. build the automaton */
    t = pc_now();
    static aho_t ac;
    if (ac_build_signatures(&ac) != 0) pc_die("automaton build failed");
    S.t.build = pc_now() - t;

    /* 2. scan every byte */
    t = pc_now();
    matchvec_t m = {0};
    scan_range(&ac, img.data, img.size, 0, img.size, &m);
    S.nmatches = m.n;
    S.t.scan = pc_now() - t;

    /* 3. headers -> candidates, collect footers */
    t = pc_now();
    candvec_t cands = {0};
    u64vec_t pdf_footers = {0};
    make_candidates(&m, &cands, &pdf_footers);
    S.ncand = cands.n;
    S.t.pair = pc_now() - t;

    /* 4. validate each candidate as a contiguous file */
    t = pc_now();
    double *tv = prof ? pc_xcalloc(cands.n, sizeof *tv) : NULL;
    double *tg = prof ? pc_xcalloc(cands.n, sizeof *tg) : NULL;
    for (size_t i = 0; i < cands.n; i++) {
        double t1 = prof ? pc_now() : 0;
        validate_candidate(&img, &pdf_footers, &cands.v[i]);
        if (prof) tv[i] = pc_now() - t1;
    }
    S.t.validate = pc_now() - t;

    /* 5. bifragment gap carving for the ones that failed */
    t = pc_now();
    if (opt.gap_carving)
        for (size_t i = 0; i < cands.n; i++) {
            double t1 = prof ? pc_now() : 0;
            gapcarve_candidate(&img, &opt, &cands.v[i]);
            if (prof) tg[i] = pc_now() - t1;
            S.gap_configs += cands.v[i].configs;
        }
    S.t.gap = pc_now() - t;

    /* 6. drop detections nested inside recovered files */
    t = pc_now();
    S.nnested = filter_nested(&cands);
    S.t.filter = pc_now() - t;

    /* 7. hash + write recovered files */
    t = pc_now();
    for (size_t i = 0; i < cands.n; i++) {
        cand_t *c = &cands.v[i];
        S.recovered_bytes += extract_candidate(&img, c, outdir, opt.write_files);
        if (c->status == ST_CONTIG) S.ncontig++;
        if (c->status == ST_FRAG) S.nfrag++;
    }
    S.t.extract = pc_now() - t;

    /* 8. entropy map */
    t = pc_now();
    uint64_t nblocks = (img.size + opt.block - 1) / opt.block;
    uint8_t *emap = pc_xmalloc((size_t)nblocks);
    entropy_range(img.data, img.size, opt.block, 0, nblocks, emap, S.ent_hist);
    char path[4096];
    snprintf(path, sizeof path, "%s/entropy.bin", outdir);
    FILE *ef = fopen(path, "wb");
    if (ef) { fwrite(emap, 1, (size_t)nblocks, ef); fclose(ef); }
    S.t.entropy = pc_now() - t;

    /* 9. report */
    t = pc_now();
    snprintf(path, sizeof path, "%s/report.json", outdir);
    S.t.total = pc_now() - T0; /* provisional, rewritten below */
    if (write_report_json(path, &S, &cands) != 0) pc_die("cannot write %s", path);
    S.t.report = pc_now() - t;
    S.t.total = pc_now() - T0;
    write_report_json(path, &S, &cands); /* final timings (cheap rewrite) */

    if (!quiet) {
        printf("ParaCarve (sequential) - %s, %.1f MiB\n", in, (double)img.size / (1 << 20));
        printf("  signature hits : %zu   candidates: %zu\n", S.nmatches, S.ncand);
        printf("  recovered      : %zu contiguous + %zu fragmented (%zu nested dropped)\n",
               S.ncontig, S.nfrag, S.nnested);
        printf("  gap configs    : %llu\n", (unsigned long long)S.gap_configs);
        printf("  time (s)       : scan %.3f | validate %.3f | gap %.3f | extract %.3f | "
               "entropy %.3f | total %.3f\n",
               S.t.scan, S.t.validate, S.t.gap, S.t.extract, S.t.entropy, S.t.total);
        printf("  report         : %s\n", path);
    }
    print_timing_line(stdout, &S);

    if (prof) {
        FILE *pf = fopen(prof, "w");
        if (!pf) pc_die("cannot write %s", prof);
        fprintf(pf, "offset,type,status,configs,validate_s,gap_s\n");
        for (size_t i = 0; i < cands.n; i++)
            fprintf(pf, "%llu,%s,%d,%u,%.9f,%.9f\n", (unsigned long long)cands.v[i].start,
                    FT[cands.v[i].type].name, cands.v[i].status, cands.v[i].configs, tv[i], tg[i]);
        fclose(pf);
        free(tv);
        free(tg);
    }

    free(emap);
    free(cands.v);
    u64vec_free(&pdf_footers);
    matchvec_free(&m);
    image_close(&img);
    return 0;
}
