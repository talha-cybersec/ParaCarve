#!/usr/bin/env bash
# Phase 2 scaling benchmark: sequential vs OpenMP for several thread counts.
#
#   bench/run_scaling.sh [LABEL] [SIZES_MB...]
#   env: RUNS (default 5)  THREADS (default "1 2 3 4")
#
# For each image size: generate the image if missing (same seeds as Phase 1),
# one warm-up run, then RUNS timed runs of the sequential version and of the
# OpenMP version for every thread count, all in the same session so speedup
# is always measured against a baseline from the same machine and moment.
# EVERY parallel run is checked against the sequential output (tools/compare.py).
# Results: bench/results/<LABEL>/scaling.csv (+ sysinfo.txt)
set -euo pipefail
cd "$(dirname "$0")/.."

LABEL=${1:-$(hostname)}
shift || true
SIZES=${*:-"512 1024 2048"}
RUNS=${RUNS:-5}
THREADS=${THREADS:-"1 2 3 4"}
RES=bench/results/$LABEL
mkdir -p images "$RES"
make -s

{
  echo "date: $(date -Iseconds)"
  echo "commit: $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
  echo "compiler: $(${CC:-cc} --version | head -1)"
  echo "flags: -O2 -std=c11 (-fopenmp for paracarve-omp)"
  echo "--- lscpu"; lscpu 2>/dev/null | grep -E "Model name|^CPU\(s\)|Thread|Core|Socket|MHz|L1d|L2|L3" || true
  echo "--- memory"; free -h 2>/dev/null | head -2 || true
  echo "--- os"; uname -srm
} > "$RES/sysinfo.txt"

CSV=$RES/scaling.csv
echo "size_mb,version,threads,run,files,fragmented,gap_configs,scan,pair,validate,gap,filter,extract,entropy,report,total,identical" > "$CSV"

parse() {  # $1=size $2=version $3=threads $4=run $5=PC_TIMING json $6=identical
  python3 - "$@" <<'EOF'
import json, sys
s, v, t, r, d, ok = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], json.loads(sys.argv[5]), sys.argv[6]
keys = ["files", "fragmented", "gap_configs", "scan", "pair", "validate", "gap", "filter",
        "extract", "entropy", "report", "total"]
print(",".join([s, v, t, r] + [str(d[k]) for k in keys] + [ok]))
EOF
}

for S in $SIZES; do
  IMG=images/bench_${S}.dd
  TRUTH=images/bench_${S}.truth.json
  if [ ! -f "$IMG" ]; then
    python3 tools/imagegen/imagegen.py --size-mb "$S" --seed "$S" --frag-rate 0.2 \
        --out "$IMG" --truth "$TRUTH" > /dev/null
  fi
  REF=out/scal_${S}_ref
  rm -rf "$REF"; build/paracarve-seq -q -i "$IMG" -o "$REF" > /dev/null     # warm-up + reference
  python3 tools/eval.py "$TRUTH" "$REF/report.json" > "$RES/accuracy_${S}.txt" || true
  head -1 "$RES/accuracy_${S}.txt"

  for r in $(seq 1 "$RUNS"); do
    OUT=out/scal_${S}_seq; rm -rf "$OUT"
    line=$(build/paracarve-seq -q -i "$IMG" -o "$OUT" | grep '^PC_TIMING' | sed 's/^PC_TIMING //')
    parse "$S" seq 1 "$r" "$line" ref >> "$CSV"
    echo "  ${S} MB seq run $r: $(tail -1 "$CSV" | cut -d, -f16) s"
    for T in $THREADS; do
      OUT=out/scal_${S}_omp${T}; rm -rf "$OUT"
      line=$(build/paracarve-omp -q -t "$T" -i "$IMG" -o "$OUT" | grep '^PC_TIMING' | sed 's/^PC_TIMING //')
      if python3 tools/compare.py "$REF" "$OUT" --check-disk > "$OUT.cmp"; then ok=yes; else ok=NO; fi
      parse "$S" omp "$T" "$r" "$line" "$ok" >> "$CSV"
      echo "  ${S} MB omp t=$T run $r: $(tail -1 "$CSV" | cut -d, -f16) s identical=$ok"
    done
  done
done
echo "results in $CSV"
