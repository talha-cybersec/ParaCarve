#!/usr/bin/env bash
# Phase 1 baseline benchmark: sequential ParaCarve on several image sizes.
#
#   bench/run_baseline.sh [LABEL] [SIZES_MB...]
#   e.g.  bench/run_baseline.sh talha-laptop 256 512 1024 2048
#
# For each size: generate the image (fixed seed) if missing, do one warm-up
# run (loads the image into the OS page cache), then RUNS timed runs.
# Results: bench/results/<LABEL>/runs.csv (+ sysinfo.txt, accuracy JSON).
set -euo pipefail
cd "$(dirname "$0")/.."

LABEL=${1:-$(hostname)}
shift || true
SIZES=${*:-"256 512 1024 2048"}
RUNS=${RUNS:-5}
FRAG=${FRAG:-0.2}
BIN=build/paracarve-seq
RES=bench/results/$LABEL
mkdir -p images "$RES"
make -s

{
  echo "date: $(date -Iseconds)"
  echo "commit: $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
  echo "compiler: $(${CC:-cc} --version | head -1)"
  echo "flags: -O2 -std=c11"
  echo "--- lscpu"; lscpu 2>/dev/null | grep -E "Model name|^CPU\(s\)|Thread|Core|Socket|MHz|L1d|L2|L3" || true
  echo "--- memory"; free -h 2>/dev/null | head -2 || true
  echo "--- os"; uname -srm
} > "$RES/sysinfo.txt"

CSV=$RES/runs.csv
echo "size_mb,run,image_size,files,fragmented,gap_configs,scan,pair,validate,gap,filter,extract,entropy,report,total" > "$CSV"

for S in $SIZES; do
  IMG=images/bench_${S}.dd
  TRUTH=images/bench_${S}.truth.json
  if [ ! -f "$IMG" ]; then
    echo "generating $IMG"
    python3 tools/imagegen/imagegen.py --size-mb "$S" --seed "$S" --frag-rate "$FRAG" \
        --out "$IMG" --truth "$TRUTH" > "$RES/image_${S}.json"
  fi
  OUT=out/bench_${S}
  rm -rf "$OUT"; $BIN -q -i "$IMG" -o "$OUT" > /dev/null          # warm-up
  python3 tools/eval.py "$TRUTH" "$OUT/report.json" --json "$RES/accuracy_${S}.json" > "$RES/accuracy_${S}.txt" || true
  head -1 "$RES/accuracy_${S}.txt"
  for r in $(seq 1 "$RUNS"); do
    rm -rf "$OUT"
    line=$($BIN -q -i "$IMG" -o "$OUT" | grep '^PC_TIMING' | sed 's/^PC_TIMING //')
    python3 - "$S" "$r" "$line" >> "$CSV" <<'EOF'
import json, sys
s, r, d = sys.argv[1], sys.argv[2], json.loads(sys.argv[3])
keys = ["image_size", "files", "fragmented", "gap_configs", "scan", "pair", "validate", "gap",
        "filter", "extract", "entropy", "report", "total"]
print(",".join([s, r] + [str(d[k]) for k in keys]))
EOF
    echo "  size ${S} MB run $r: $(tail -1 "$CSV" | awk -F, '{print $NF}') s"
  done
done
echo "results in $CSV"
