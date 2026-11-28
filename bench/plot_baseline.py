#!/usr/bin/env python3
"""Plot Phase 1 baseline results from bench/results/<label>/runs.csv.

usage: plot_baseline.py bench/results/<label>
Writes: summary.csv, fig_total.png, fig_stages.png into the same folder.
"""
import csv
import statistics
import sys
from collections import defaultdict

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

STAGES = [("scan", "Scan (Aho-Corasick)"), ("validate", "Validate"), ("gap", "Gap carving"),
          ("extract", "Extract + SHA-256"), ("entropy", "Entropy map"), ("other", "Other")]
# reference categorical palette, fixed order (light mode)
COLORS = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#8c8c8c"]
INK, INK2, GRID = "#191919", "#666666", "#e6e6e6"


def main():
    d = sys.argv[1]
    rows = list(csv.DictReader(open(f"{d}/runs.csv")))
    by = defaultdict(list)
    for r in rows:
        by[int(r["size_mb"])].append(r)
    sizes = sorted(by)

    med = {}
    with open(f"{d}/summary.csv", "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["size_mb", "runs", "files", "fragmented", "gap_configs", "total_median",
                    "total_min", "total_max", "throughput_mb_s"] + [k for k, _ in STAGES])
        for s in sizes:
            rs = by[s]
            tot = [float(r["total"]) for r in rs]
            m = {k: statistics.median(float(r[k]) for r in rs)
                 for k in ("scan", "validate", "gap", "extract", "entropy")}
            m["other"] = statistics.median(float(r["pair"]) + float(r["filter"]) + float(r["report"])
                                           for r in rs)
            m["total"] = statistics.median(tot)
            med[s] = m
            w.writerow([s, len(rs), rs[0]["files"], rs[0]["fragmented"], rs[0]["gap_configs"],
                        f"{m['total']:.3f}", f"{min(tot):.3f}", f"{max(tot):.3f}",
                        f"{s / m['total']:.1f}"] + [f"{m[k]:.3f}" for k, _ in STAGES])

    plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10, "axes.edgecolor": INK2,
                         "axes.labelcolor": INK, "xtick.color": INK2, "ytick.color": INK2})

    # Figure 1: total time vs image size
    fig, ax = plt.subplots(figsize=(6.2, 3.4), dpi=200)
    tot_med = [med[s]["total"] for s in sizes]
    lo = [min(float(r["total"]) for r in by[s]) for s in sizes]
    hi = [max(float(r["total"]) for r in by[s]) for s in sizes]
    ax.plot(sizes, tot_med, color=COLORS[0], lw=2, marker="o", ms=6, zorder=3)
    ax.fill_between(sizes, lo, hi, color=COLORS[0], alpha=0.15, lw=0)
    for s, t in zip(sizes, tot_med):
        ax.annotate(f"{t:.1f} s", (s, t), textcoords="offset points", xytext=(0, 8), ha="center",
                    color=INK, fontsize=9)
    ax.set_xscale("log", base=2)
    ax.set_xticks(sizes, [f"{s} MB" if s < 1024 else f"{s // 1024} GB" for s in sizes])
    ax.set_xlabel("Disk image size")
    ax.set_ylabel("Wall-clock time (s)")
    ax.set_ylim(0, max(hi) * 1.18)
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.spines[["top", "right"]].set_visible(False)
    ax.set_title("Sequential ParaCarve: total time (median of runs, band = min-max)",
                 fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_total.png")

    # Figure 2: per-stage breakdown (stacked)
    fig, ax = plt.subplots(figsize=(6.2, 3.6), dpi=200)
    labels = [f"{s} MB" if s < 1024 else f"{s // 1024} GB" for s in sizes]
    bottom = [0.0] * len(sizes)
    for (k, name), c in zip(STAGES, COLORS):
        vals = [med[s][k] for s in sizes]
        ax.bar(labels, vals, bottom=bottom, color=c, width=0.55, label=name,
               edgecolor="white", linewidth=1.5)
        bottom = [b + v for b, v in zip(bottom, vals)]
    for i, s in enumerate(sizes):
        ax.annotate(f"{med[s]['total']:.1f} s", (i, bottom[i]), textcoords="offset points",
                    xytext=(0, 4), ha="center", color=INK, fontsize=9)
    ax.set_ylabel("Median time (s)")
    ax.set_ylim(0, max(bottom) * 1.15)
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.set_axisbelow(True)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, fontsize=8.5, loc="upper left", ncol=2)
    ax.set_title("Where the time goes, per stage", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_stages.png")
    print(open(f"{d}/summary.csv").read())


if __name__ == "__main__":
    main()
