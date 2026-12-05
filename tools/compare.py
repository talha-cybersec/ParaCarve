#!/usr/bin/env python3
"""Side-by-side correctness check: parallel output vs sequential output.

Compares two ParaCarve output folders produced from the SAME image:
  * the list of recovered files: type, offset, length, fragments, SHA-256
    and gap-carving configuration count (must be identical, in order);
  * the summary statistics (signature hits, candidates, contiguous,
    fragmented, nested, gap configurations, recovered bytes);
  * the entropy map (entropy.bin, byte for byte) and its histogram;
  * if files were written: the set of file names on disk and each file's
    SHA-256 against the report.

usage: compare.py SEQ_OUTDIR PAR_OUTDIR [--json OUT] [--check-disk]
Exit code 0 only if everything is identical.
"""
import argparse
import hashlib
import json
import os
import sys

EXT = {"jpeg": "jpg", "png": "png", "gif": "gif", "pdf": "pdf", "zip": "zip"}


def disk_files(out):
    names = set()
    for e in EXT.values():
        d = os.path.join(out, e)
        if os.path.isdir(d):
            names |= {f"{e}/{n}" for n in os.listdir(d)}
    return names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("seq")
    ap.add_argument("par")
    ap.add_argument("--json", default=None)
    ap.add_argument("--check-disk", action="store_true")
    a = ap.parse_args()

    rs = json.load(open(os.path.join(a.seq, "report.json")))
    rp = json.load(open(os.path.join(a.par, "report.json")))
    checks = {}
    checks["files_identical"] = rs["files"] == rp["files"]
    checks["stats_identical"] = rs["stats"] == rp["stats"]
    checks["entropy_hist_identical"] = rs["entropy_hist_bits"] == rp["entropy_hist_bits"]
    es = open(os.path.join(a.seq, "entropy.bin"), "rb").read()
    ep = open(os.path.join(a.par, "entropy.bin"), "rb").read()
    checks["entropy_map_identical"] = es == ep

    if a.check_disk:
        ds, dp = disk_files(a.seq), disk_files(a.par)
        checks["disk_names_identical"] = ds == dp
        ok = True
        for f in rp["files"]:
            p = os.path.join(a.par, EXT[f["type"]], f"{f['offset']:012d}.{EXT[f['type']]}")
            if hashlib.sha256(open(p, "rb").read()).hexdigest() != f["sha256"]:
                ok = False
                break
        checks["disk_sha256_match"] = ok

    res = {"seq_version": rs["version"], "par_version": rp["version"], "par_workers": rp["workers"],
           "files": len(rs["files"]), "fragmented": rs["stats"]["fragmented"],
           "entropy_blocks": len(es), **checks, "all_identical": all(checks.values())}
    if not checks["files_identical"]:
        a_ = {(f["offset"], f["sha256"]) for f in rs["files"]}
        b_ = {(f["offset"], f["sha256"]) for f in rp["files"]}
        res["only_in_seq"] = sorted(a_ - b_)[:10]
        res["only_in_par"] = sorted(b_ - a_)[:10]
    print(f"{rp['version']} x{rp['workers']}: files {len(rp['files'])}/{len(rs['files'])} "
          + " ".join(f"{k}={'OK' if v else 'DIFF'}" for k, v in checks.items())
          + ("  => IDENTICAL" if res["all_identical"] else "  => MISMATCH"))
    if a.json:
        json.dump(res, open(a.json, "w"), indent=1)
    sys.exit(0 if res["all_identical"] else 1)


if __name__ == "__main__":
    main()
