#!/usr/bin/env bash
# ParaCarve experimental campaign: sequential vs OpenMP vs MPI vs hybrid.
#
#   bench/run_campaign.sh LABEL                        (e.g. talha-laptop)
#   env: RUNS (default 3)  STRONG (default "1024 2048")  UNIT (weak-scaling MB per worker, 512)
#        PMAX (largest thread/process count, default: number of CPU threads, at least 4)
#
# STRONG scaling: fixed image, 1..PMAX threads (OpenMP) / processes (MPI) /
#                 processes x threads (hybrid).
# WEAK scaling:   UNIT MB of image per worker: 1 worker -> UNIT MB, 2 -> 2*UNIT, 4 -> 4*UNIT.
# LOAD BALANCE:   MPI task farm vs static block split (2 processes).
# Every parallel run is compared with the sequential output (tools/compare.py);
# the column "identical" must be "yes".
# Results: bench/results/<LABEL>/campaign.csv (+ sysinfo.txt) -> bench/analyze_campaign.py
set -euo pipefail
cd "$(dirname "$0")/.."

LABEL=${1:-$(hostname)}
RUNS=${RUNS:-3}
STRONG=${STRONG:-"1024 2048"}
UNIT=${UNIT:-512}
NCPU=$(nproc)
PMAX=${PMAX:-$(( NCPU < 4 ? 4 : NCPU ))}
RES=bench/results/$LABEL
mkdir -p images "$RES" out
make -s
[ -x build/paracarve-mpi ] || { echo "MPI not built: sudo apt install libopenmpi-dev openmpi-bin"; exit 1; }
export OMPI_MCA_mpi_yield_when_idle=1 OMPI_MCA_btl_vader_single_copy_mechanism=none
[ "$(id -u)" = 0 ] && export OMPI_ALLOW_RUN_AS_ROOT=1 OMPI_ALLOW_RUN_AS_ROOT_CONFIRM=1
MPIRUN="mpirun --oversubscribe --bind-to none"

{
  echo "date: $(date -Iseconds)"
  echo "commit: $(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
  echo "compiler: $(${CC:-cc} --version | head -1)"
  echo "mpi: $(mpirun --version 2>/dev/null | head -1)"
  echo "flags: -O2 -std=c11 (-fopenmp for OpenMP/hybrid)"
  echo "--- lscpu"; lscpu 2>/dev/null | grep -E "Model name|^CPU\(s\)|Thread|Core|Socket|MHz|L1d|L2|L3" || true
  echo "--- memory"; free -h 2>/dev/null | head -2 || true
  echo "--- os"; uname -srm
} > "$RES/sysinfo.txt"

CSV=$RES/campaign.csv
[ -f "$CSV" ] || echo "experiment,size_mb,paradigm,procs,threads,run,files,fragmented,gap_configs,scan,validate,gap,extract,entropy,total,comm_max,comm_bytes,identical" > "$CSV"

image() {  # make sure image of $1 MB exists
  local S=$1
  if [ ! -f "images/bench_${S}.dd" ]; then
    echo "generating ${S} MB test image"
    python3 tools/imagegen/imagegen.py --size-mb "$S" --seed "$S" --frag-rate 0.2 \
        --out "images/bench_${S}.dd" --truth "images/bench_${S}.truth.json" > /dev/null
  fi
}

# run EXPERIMENT SIZE PARADIGM PROCS THREADS RUN REFDIR -- command...
run() {
  local E=$1 S=$2 PAR=$3 P=$4 T=$5 R=$6 REF=$7; shift 8
  local OUT=out/camp_${PAR}_${P}x${T}
  rm -rf "$OUT"
  local res; res=$("$@" -q -i "images/bench_${S}.dd" -o "$OUT")
  local ok=ref
  if [ "$PAR" != seq ]; then
    if python3 tools/compare.py "$REF" "$OUT" --check-disk > "$OUT.cmp"; then ok=yes; else ok=NO; fi
  fi
  python3 - "$E" "$S" "$PAR" "$P" "$T" "$R" "$ok" "$res" >> "$CSV" <<'EOF'
import json, sys
e, s, par, p, t, r, ok, res = sys.argv[1:9]
lines = res.splitlines()
d = json.loads([l for l in lines if l.startswith("PC_TIMING")][0][10:])
m = [l for l in lines if l.startswith("PC_MPI")]
mm = json.loads(m[0][7:]) if m else {"comm_max": 0, "comm_bytes": 0}
keys = ["files", "fragmented", "gap_configs", "scan", "validate", "gap", "extract", "entropy", "total"]
print(",".join([e, s, par, p, t, r] + [str(d[k]) for k in keys] + [str(mm["comm_max"]), str(mm["comm_bytes"]), ok]))
EOF
  printf "  %-7s %-6s %5s MB  %sx%s  run %s: %7.2f s  identical=%s\n" "$E" "$PAR" "$S" "$P" "$T" "$R" \
      "$(tail -1 "$CSV" | cut -d, -f15)" "$ok"
}

# powers of two up to PMAX, plus PMAX
counts() { local c=1; while [ $c -le "$PMAX" ]; do echo $c; c=$((c * 2)); done; [ $((c / 2)) -ne "$PMAX" ] && echo "$PMAX"; true; }

for S in $STRONG; do
  image "$S"
  REF=out/camp_ref_$S; rm -rf "$REF"
  build/paracarve-seq -q -i "images/bench_${S}.dd" -o "$REF" > /dev/null          # warm-up + reference
  python3 tools/eval.py "images/bench_${S}.truth.json" "$REF/report.json" > "$RES/accuracy_${S}.txt" || true
  head -1 "$RES/accuracy_${S}.txt"
  for R in $(seq 1 "$RUNS"); do
    run strong "$S" seq 1 1 "$R" "$REF" -- build/paracarve-seq
    for p in $(counts); do
      run strong "$S" omp 1 "$p" "$R" "$REF" -- build/paracarve-omp -t "$p"
      run strong "$S" mpi "$p" 1 "$R" "$REF" -- $MPIRUN -np "$p" build/paracarve-mpi
    done
    for pt in "1 2" "2 1" "2 2"; do
      set -- $pt
      run strong "$S" hybrid "$1" "$2" "$R" "$REF" -- env OMP_NUM_THREADS="$2" $MPIRUN -np "$1" build/paracarve-hybrid
    done
    run balance "$S" mpi-static 2 1 "$R" "$REF" -- $MPIRUN -np 2 build/paracarve-mpi -s static
  done
done

# weak scaling: UNIT MB per worker
for w in 1 2 4; do
  S=$(( UNIT * w ))
  image "$S"
  REF=out/camp_ref_$S
  if [ ! -f "$REF/report.json" ]; then rm -rf "$REF"; build/paracarve-seq -q -i "images/bench_${S}.dd" -o "$REF" > /dev/null; fi
  for R in $(seq 1 "$RUNS"); do
    run weak "$S" seq 1 1 "$R" "$REF" -- build/paracarve-seq
    run weak "$S" omp 1 "$w" "$R" "$REF" -- build/paracarve-omp -t "$w"
    run weak "$S" mpi "$w" 1 "$R" "$REF" -- $MPIRUN -np "$w" build/paracarve-mpi
  done
done
rm -rf out/camp_*
echo "results in $CSV"
