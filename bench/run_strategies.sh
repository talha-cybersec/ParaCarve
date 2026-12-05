#!/usr/bin/env bash
# Phase 2 load-balancing study at a fixed thread count:
# scheduling policy, largest-first ordering, candidate- vs configuration-level
# gap carving. Every run is checked against the sequential output.
#
#   bench/run_strategies.sh [LABEL] [SIZE_MB] [THREADS]      env: RUNS (default 3)
set -euo pipefail
cd "$(dirname "$0")/.."
LABEL=${1:-$(hostname)}
S=${2:-1024}
T=${3:-2}
RUNS=${RUNS:-3}
RES=bench/results/$LABEL
mkdir -p "$RES"
make -s
IMG=images/bench_${S}.dd
REF=out/strat_ref
rm -rf "$REF"; build/paracarve-seq -q -i "$IMG" -o "$REF" > /dev/null

CSV=$RES/strategies.csv
echo "variant,size_mb,threads,run,validate,gap,total,gap_configs,gap_evaluated,identical" > "$CSV"
declare -A VAR=(
  [dynamic1_lpt]="-s dynamic -c 1"
  [static_lpt]="-s static -c 0"
  [guided_lpt]="-s guided -c 0"
  [dynamic1_imageorder]="-s dynamic -c 1 -L"
  [config_level]="-s dynamic -c 1 -g config"
)
for r in $(seq 1 "$RUNS"); do
  for v in dynamic1_lpt static_lpt guided_lpt dynamic1_imageorder config_level; do
    OUT=out/strat_$v; rm -rf "$OUT"
    res=$(build/paracarve-omp -q -t "$T" ${VAR[$v]} -i "$IMG" -o "$OUT")
    if python3 tools/compare.py "$REF" "$OUT" > /dev/null; then ok=yes; else ok=NO; fi
    python3 - "$v" "$S" "$T" "$r" "$ok" "$res" >> "$CSV" <<'EOF'
import json, sys
v, s, t, r, ok, res = sys.argv[1:7]
d = json.loads([l for l in res.splitlines() if l.startswith("PC_TIMING")][0][10:])
w = [l for l in res.splitlines() if l.startswith("PC_GAPWORK")][0].split()[1]
print(",".join([v, s, t, r, str(d["validate"]), str(d["gap"]), str(d["total"]),
                str(d["gap_configs"]), w, ok]))
EOF
    echo "  $v run $r: $(tail -1 "$CSV")"
  done
done
echo "results in $CSV"
