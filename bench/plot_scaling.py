#!/usr/bin/env python3
"""Speedup / efficiency tables and figures from bench/results/<label>/scaling.csv.

usage: plot_scaling.py bench/results/<label>
Writes: scaling_summary.csv, fig_speedup.png, fig_efficiency.png, fig_stage_speedup.png
Speedup S(p) = T_seq / T_omp(p), using medians of the runs; efficiency E = S / p.
"""
import csv
import statistics
import sys
from collections import defaultdict

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

COLORS = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#8c8c8c"]
INK, INK2, GRID = "#191919", "#666666", "#e6e6e6"
STAGES = ["scan", "validate", "gap", "extract", "entropy"]


def lbl(s):
    return f"{s} MB" if s < 1024 else f"{s // 1024} GB"


def main():
    d = sys.argv[1]
    rows = list(csv.DictReader(open(f"{d}/scaling.csv")))
    g = defaultdict(list)
    for r in rows:
        g[(int(r["size_mb"]), r["version"], int(r["threads"]))].append(r)
    sizes = sorted({k[0] for k in g})
    threads = sorted({k[2] for k in g if k[1] == "omp"})

    def med(key, field="total"):
        return statistics.median(float(r[field]) for r in g[key])

    out = []
    for s in sizes:
        tseq = med((s, "seq", 1))
        tseq_runs = [float(r["total"]) for r in g[(s, "seq", 1)]]
        out.append({"size_mb": s, "version": "seq", "threads": 1, "runs": len(tseq_runs),
                    "median": tseq, "min": min(tseq_runs), "max": max(tseq_runs),
                    "speedup": 1.0, "efficiency": 1.0, "identical": "ref",
                    **{f"{st}": med((s, "seq", 1), st) for st in STAGES}})
        for t in threads:
            k = (s, "omp", t)
            tt = [float(r["total"]) for r in g[k]]
            m = statistics.median(tt)
            ident = all(r["identical"] == "yes" for r in g[k])
            out.append({"size_mb": s, "version": "omp", "threads": t, "runs": len(tt), "median": m,
                        "min": min(tt), "max": max(tt), "speedup": tseq / m,
                        "efficiency": tseq / m / t, "identical": "yes" if ident else "NO",
                        **{f"{st}": med(k, st) for st in STAGES}})
    with open(f"{d}/scaling_summary.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(out[0].keys()))
        w.writeheader()
        for r in out:
            w.writerow({k: (f"{v:.4f}" if isinstance(v, float) else v) for k, v in r.items()})

    plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10, "axes.edgecolor": INK2,
                         "axes.labelcolor": INK, "xtick.color": INK2, "ytick.color": INK2})

    # speedup
    fig, ax = plt.subplots(figsize=(6.2, 3.6), dpi=200)
    ax.plot(threads, threads, color=INK2, lw=1.2, ls="--", label="Ideal (linear)")
    ax.axvline(2, color=GRID, lw=6, zorder=0)
    ax.text(2.05, 0.3, "2 physical cores", color=INK2, fontsize=8.5)
    for i, s in enumerate(sizes):
        sp = [r["speedup"] for r in out if r["size_mb"] == s and r["version"] == "omp"]
        ax.plot(threads, sp, color=COLORS[i], lw=2, marker="o", ms=6, label=lbl(s))
    ax.set_xticks(threads)
    ax.set_xlabel("OpenMP threads")
    ax.set_ylabel("Speedup  T_seq / T_par")
    ax.set_ylim(0, max(threads) + 0.3)
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, fontsize=8.5, loc="upper left")
    ax.set_title("Speedup over the sequential baseline (median of runs)", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_speedup.png")

    # efficiency
    fig, ax = plt.subplots(figsize=(6.2, 3.4), dpi=200)
    ax.axhline(1.0, color=INK2, lw=1.2, ls="--", label="Ideal (100 %)")
    for i, s in enumerate(sizes):
        ef = [r["efficiency"] for r in out if r["size_mb"] == s and r["version"] == "omp"]
        ax.plot(threads, ef, color=COLORS[i], lw=2, marker="o", ms=6, label=lbl(s))
    ax.set_xticks(threads)
    ax.set_xlabel("OpenMP threads")
    ax.set_ylabel("Efficiency  S / p")
    ax.set_ylim(0, 1.15)
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, fontsize=8.5, loc="lower left")
    ax.set_title("Parallel efficiency", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_efficiency.png")

    # per-stage speedup at 2 threads, largest image
    big = sizes[-1]
    seqk, k2 = (big, "seq", 1), (big, "omp", 2)
    names = ["Scan", "Validate", "Gap carving", "Extract", "Entropy", "Total"]
    vals = [med(seqk, st) / med(k2, st) for st in STAGES] + [med(seqk) / med(k2)]
    fig, ax = plt.subplots(figsize=(6.2, 3.2), dpi=200)
    bars = ax.bar(names, vals, color=[COLORS[0]] * 5 + [COLORS[1]], width=0.55)
    ax.axhline(2.0, color=INK2, lw=1.2, ls="--")
    ax.text(-0.45, 2.22, "dashed line = ideal 2x", color=INK2, fontsize=8.5, ha="left", va="bottom")
    for b, v in zip(bars, vals):
        ax.annotate(f"{v:.2f}x", (b.get_x() + b.get_width() / 2, v), textcoords="offset points",
                    xytext=(0, 3), ha="center", fontsize=8.5, color=INK)
    ax.set_ylabel("Speedup at 2 threads")
    ax.set_ylim(0, 2.5)
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.set_axisbelow(True)
    ax.spines[["top", "right"]].set_visible(False)
    ax.set_title(f"Per-stage speedup, 2 threads, {lbl(big)} image", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_stage_speedup.png")
    print(open(f"{d}/scaling_summary.csv").read())


if __name__ == "__main__":
    main()
