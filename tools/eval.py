#!/usr/bin/env python3
"""Score a ParaCarve report against the generator's ground truth.

A recovered file counts as correct (true positive) only if its type, first
offset, fragment layout and SHA-256 all match a ground-truth file.

usage: eval.py TRUTH.json REPORT.json [--require-precision P] [--require-recall R] [--json OUT]
"""
import argparse
import json
import sys
from collections import Counter


def key(x):
    return (x["type"], tuple(tuple(f) for f in x["fragments"]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("truth")
    ap.add_argument("report")
    ap.add_argument("--require-precision", type=float, default=None)
    ap.add_argument("--require-recall", type=float, default=None)
    ap.add_argument("--json", default=None)
    a = ap.parse_args()

    truth = json.load(open(a.truth))["files"]
    rep = json.load(open(a.report))["files"]
    want = {key(x): x["sha256"] for x in truth}
    got = {key(x): x["sha256"] for x in rep}

    tp = [k for k in got if k in want and want[k] == got[k]]
    fp = [k for k in got if k not in want or want[k] != got[k]]
    fn = [k for k in want if k not in got or want[k] != got[k]]

    prec = len(tp) / len(got) if got else 1.0
    rec = len(tp) / len(want) if want else 1.0
    frag_want = [k for k in want if len(k[1]) == 2]
    frag_tp = [k for k in tp if len(k[1]) == 2]
    frag_rec = len(frag_tp) / len(frag_want) if frag_want else 1.0

    by_type = {}
    for t in sorted({k[0] for k in want} | {k[0] for k in got}):
        w = sum(1 for k in want if k[0] == t)
        g = sum(1 for k in tp if k[0] == t)
        by_type[t] = {"truth": w, "recovered_ok": g}

    res = {"truth_files": len(want), "reported": len(got), "true_pos": len(tp),
           "false_pos": len(fp), "false_neg": len(fn), "precision": prec, "recall": rec,
           "fragmented_truth": len(frag_want), "fragmented_recovered": len(frag_tp),
           "fragmented_recall": frag_rec, "by_type": by_type}
    print(f"truth={len(want)} reported={len(got)} TP={len(tp)} FP={len(fp)} FN={len(fn)} "
          f"precision={prec:.4f} recall={rec:.4f} "
          f"fragmented={len(frag_tp)}/{len(frag_want)}")
    for t, v in by_type.items():
        print(f"  {t:5s} {v['recovered_ok']}/{v['truth']}")
    if fn[:5]:
        print("  missed (first 5):", Counter(k[0] for k in fn).most_common(), fn[:5])
    if fp[:5]:
        print("  false positives (first 5):", fp[:5])
    if a.json:
        json.dump(res, open(a.json, "w"), indent=1)

    ok = True
    if a.require_precision is not None and prec < a.require_precision:
        ok = False
    if a.require_recall is not None and rec < a.require_recall:
        ok = False
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    try:
        main()
    except BrokenPipeError:   # output piped into head
        sys.exit(0)
