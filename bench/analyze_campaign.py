#!/usr/bin/env python3
"""Tables and figures from bench/results/<label>/campaign.csv (bench/run_campaign.sh).

usage: analyze_campaign.py bench/results/<label>
Writes into that folder:
  strong_summary.csv  weak_summary.csv  balance_summary.csv
  fig_strong_speedup.png  fig_strong_efficiency.png  fig_weak.png  fig_paradigms.png
Speedup S = T_seq / T_par (medians, same image, same session); efficiency E = S / p,
p = processes x threads. Weak-scaling efficiency = T_seq(1 unit) / T_par(p workers, p units).
"""
import csv
import statistics
import sys
from collections import defaultdict

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

COL = {"omp": "#257de0", "mpi": "#f47230", "hybrid": "#00b894", "mpi-static": "#f2a600"}
INK, INK2, GRID = "#191919", "#666666", "#e6e6e6"
NAME = {"omp": "OpenMP", "mpi": "MPI", "hybrid": "Hybrid MPI+OpenMP", "mpi-static": "MPI, static split",
        "seq": "Sequential"}


def lbl(s):
    return f"{s} MB" if s < 1024 else f"{s // 1024} GB"


def main():
    d = sys.argv[1]
    rows = list(csv.DictReader(open(f"{d}/campaign.csv")))
    g = defaultdict(list)
    for r in rows:
        g[(r["experiment"], int(r["size_mb"]), r["paradigm"], int(r["procs"]), int(r["threads"]))].append(r)

    def med(key, f="total"):
        return statistics.median(float(x[f]) for x in g[key])

    bad = [r for r in rows if r["identical"] not in ("yes", "ref")]
    print(f"runs: {len(rows)}  parallel runs: {sum(r['identical'] == 'yes' for r in rows)}  NOT identical: {len(bad)}")

    # ---------------- strong scaling
    strong_sizes = sorted({k[1] for k in g if k[0] == "strong"})
    out = []
    for s in strong_sizes:
        tseq = med(("strong", s, "seq", 1, 1))
        for k in sorted(k for k in g if k[0] in ("strong", "balance") and k[1] == s):
            _, _, par, p, t = k
            tt = [float(x["total"]) for x in g[k]]
            m = statistics.median(tt)
            cores = p * t
            out.append(dict(size_mb=s, paradigm=par, procs=p, threads=t, cores=cores, runs=len(tt), median=m,
                            min=min(tt), max=max(tt), speedup=tseq / m, efficiency=tseq / m / cores,
                            comm_max=med(k, "comm_max"), comm_kib=med(k, "comm_bytes") / 1024,
                            gap=med(k, "gap"), validate=med(k, "validate"), scan=med(k, "scan"),
                            extract=med(k, "extract"), entropy=med(k, "entropy"),
                            identical=("ref" if par == "seq" else
                                       ("yes" if all(x["identical"] == "yes" for x in g[k]) else "NO"))))
    with open(f"{d}/strong_summary.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(out[0]))
        w.writeheader()
        for r in out:
            w.writerow({k: (f"{v:.4f}" if isinstance(v, float) else v) for k, v in r.items()})

    # ---------------- weak scaling
    wk = sorted({(k[1], k[2], k[3] * k[4]) for k in g if k[0] == "weak"})
    unit = min(k[0] for k in wk)
    t1 = med(("weak", unit, "seq", 1, 1))
    wout = []
    for s, par, p in wk:
        key = [k for k in g if k[0] == "weak" and k[1] == s and k[2] == par and k[3] * k[4] == p][0]
        m = med(key)
        tseq_s = med(("weak", s, "seq", 1, 1))
        wout.append(dict(size_mb=s, paradigm=par, workers=p if par != "seq" else 1, median=m,
                         weak_eff=t1 / m if par != "seq" else t1 / m, speedup_vs_seq_same_size=tseq_s / m,
                         identical=("ref" if par == "seq" else
                                    ("yes" if all(x["identical"] == "yes" for x in g[key]) else "NO"))))
    with open(f"{d}/weak_summary.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(wout[0]))
        w.writeheader()
        for r in wout:
            w.writerow({k: (f"{v:.4f}" if isinstance(v, float) else v) for k, v in r.items()})

    plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 10, "axes.edgecolor": INK2,
                         "axes.labelcolor": INK, "xtick.color": INK2, "ytick.color": INK2})
    big = strong_sizes[-1]
    pmax = max(r["cores"] for r in out)

    # strong speedup vs cores (largest image)
    fig, ax = plt.subplots(figsize=(6.4, 3.7), dpi=200)
    xs = sorted({r["cores"] for r in out})
    ax.plot(xs, xs, ls="--", color=INK2, lw=1.2, label="Ideal (linear)")
    for par in ("omp", "mpi"):
        pts = sorted((r["cores"], r["speedup"]) for r in out if r["size_mb"] == big and r["paradigm"] == par)
        ax.plot([p for p, _ in pts], [s for _, s in pts], marker="o", ms=6, lw=2, color=COL[par], label=NAME[par])
    hy = sorted((r["cores"], r["speedup"], r["procs"], r["threads"]) for r in out
                if r["size_mb"] == big and r["paradigm"] == "hybrid")
    ax.scatter([h[0] for h in hy], [h[1] for h in hy], s=60, color=COL["hybrid"], zorder=4,
               label="Hybrid (P x T)", edgecolor="white", linewidth=1.5)
    for h in hy:
        ax.annotate(f"{h[2]}x{h[3]}", (h[0], h[1]), textcoords="offset points", xytext=(6, -12),
                    fontsize=8, color=INK2)
    ax.set_xticks(xs)
    ax.set_xlabel("Cores requested (threads x processes)")
    ax.set_ylabel("Speedup T_seq / T_par")
    ax.set_ylim(0, max(xs) + 0.3)
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, fontsize=8.5, loc="upper left")
    ax.set_title(f"Strong scaling, {lbl(big)} image (median of runs)", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_strong_speedup.png")

    # efficiency
    fig, ax = plt.subplots(figsize=(6.4, 3.3), dpi=200)
    ax.axhline(1, ls="--", color=INK2, lw=1.2, label="Ideal")
    for par in ("omp", "mpi"):
        for s, ls in zip(strong_sizes, ("-", ":")):
            pts = sorted((r["cores"], r["efficiency"]) for r in out if r["size_mb"] == s and r["paradigm"] == par)
            ax.plot([p for p, _ in pts], [e for _, e in pts], marker="o", ms=5, lw=2, ls=ls, color=COL[par],
                    label=f"{NAME[par]}, {lbl(s)}")
    ax.set_xticks(xs)
    ax.set_ylim(0, 1.15)
    ax.set_xlabel("Cores requested")
    ax.set_ylabel("Efficiency S / p")
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, fontsize=8, loc="lower left", ncol=2)
    ax.set_title("Strong-scaling efficiency", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_strong_efficiency.png")

    # weak scaling
    fig, ax = plt.subplots(figsize=(6.4, 3.3), dpi=200)
    ax.axhline(1, ls="--", color=INK2, lw=1.2, label="Ideal (constant time)")
    for par in ("omp", "mpi"):
        pts = sorted((r["workers"], r["weak_eff"], r["size_mb"]) for r in wout if r["paradigm"] == par)
        ax.plot([p[0] for p in pts], [p[1] for p in pts], marker="o", ms=6, lw=2, color=COL[par], label=NAME[par])
        for p in pts:
            ax.annotate(lbl(p[2]), (p[0], p[1]), textcoords="offset points", xytext=(0, 7), ha="center",
                        fontsize=7.5, color=INK2)
    ax.set_xticks(sorted({r["workers"] for r in wout}))
    ax.set_ylim(0, 1.25)
    ax.set_xlabel(f"Workers (image = {unit} MB per worker)")
    ax.set_ylabel("Weak-scaling efficiency")
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, fontsize=8.5, loc="lower left")
    ax.set_title("Weak scaling: T(1 worker, 1 unit) / T(p workers, p units)", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_weak.png")

    # paradigms at 2 cores, stage breakdown (largest image)
    two = [("seq", 1, 1), ("omp", 1, 2), ("mpi", 2, 1), ("hybrid", 1, 2), ("hybrid", 2, 1), ("mpi-static", 2, 1)]
    labels, stacks = [], defaultdict(list)
    for par, p, t in two:
        r = [x for x in out if x["size_mb"] == big and x["paradigm"] == par and x["procs"] == p and x["threads"] == t]
        if not r:
            continue
        r = r[0]
        labels.append(NAME[par] if par in ("seq", "mpi-static") else f"{NAME[par].split()[0]}\n{p}x{t}")
        for st in ("scan", "validate", "gap", "extract", "entropy"):
            stacks[st].append(r[st])
        stacks["other"].append(max(0.0, r["median"] - sum(r[st] for st in ("scan", "validate", "gap", "extract", "entropy"))))
    fig, ax = plt.subplots(figsize=(6.4, 3.6), dpi=200)
    bottom = [0.0] * len(labels)
    for st, c in zip(("scan", "validate", "gap", "extract", "entropy", "other"),
                     ("#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#8c8c8c")):
        ax.bar(labels, stacks[st], bottom=bottom, color=c, width=0.6, label=st.capitalize() if st != "gap" else "Gap carving",
               edgecolor="white", linewidth=1.2)
        bottom = [b + v for b, v in zip(bottom, stacks[st])]
    for i, b in enumerate(bottom):
        ax.annotate(f"{b:.1f} s", (i, b), textcoords="offset points", xytext=(0, 3), ha="center", fontsize=8.5)
    ax.set_ylabel("Median time (s)")
    ax.set_ylim(0, max(bottom) * 1.15)
    ax.grid(axis="y", color=GRID, lw=0.8)
    ax.set_axisbelow(True)
    ax.spines[["top", "right"]].set_visible(False)
    ax.legend(frameon=False, fontsize=8, ncol=3, loc="upper right")
    ax.tick_params(axis="x", labelsize=8)
    ax.set_title(f"All paradigms on 2 cores, {lbl(big)} image: time per stage", fontsize=10, color=INK, loc="left")
    fig.tight_layout()
    fig.savefig(f"{d}/fig_paradigms.png")

    for r in out:
        print(f"{r['size_mb']:5d} {r['paradigm']:10s} {r['procs']}x{r['threads']}  {r['median']:7.2f}s  "
              f"S={r['speedup']:.2f} E={r['efficiency']:.2f} comm={r['comm_max']:.3f}s {r['comm_kib']:.0f}KiB  {r['identical']}")
    for r in wout:
        print(f"weak {r['size_mb']:5d} {r['paradigm']:6s} p={r['workers']} {r['median']:.2f}s eff={r['weak_eff']:.2f}")


if __name__ == "__main__":
    main()
