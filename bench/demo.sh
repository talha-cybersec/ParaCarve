#!/usr/bin/env bash
# ParaCarve live demonstration: sequential baseline vs every parallel version
# on the same machine, with measured speedup and a correctness check.
#
#   bench/demo.sh [SIZE_MB]        default 1024 (a 1 GB disk image)
#
# Steps: check tools -> build -> make the test image (first time only) ->
# run sequential, OpenMP, MPI and hybrid versions -> compare every output with
# the sequential one -> print the speedup table (also saved to bench/results/).
set -euo pipefail
cd "$(dirname "$0")/.."
SIZE=${1:-1024}
NCPU=$(nproc)
HALF=$(( NCPU / 2 > 0 ? NCPU / 2 : 1 ))

bold() { printf "\033[1m%s\033[0m\n" "$*"; }

bold "== ParaCarve demo: $(lscpu 2>/dev/null | sed -n 's/^Model name: *//p' | head -1), $NCPU hardware threads"
missing=""
command -v gcc > /dev/null || missing="$missing build-essential"
python3 -c "import numpy, PIL, reportlab" 2> /dev/null || missing="$missing python3-numpy python3-pil python3-reportlab"
command -v mpicc > /dev/null || missing="$missing libopenmpi-dev openmpi-bin"
if [ -n "$missing" ]; then
  echo "Missing packages. Install them with:"
  echo "  sudo apt install$missing"
  exit 1
fi

bold "== 1. Build (make)"
make -s
ls build/

IMG=images/bench_${SIZE}.dd
if [ ! -f "$IMG" ]; then
  bold "== 2. Generating a ${SIZE} MB test disk image (first time only)"
  mkdir -p images
  python3 tools/imagegen/imagegen.py --size-mb "$SIZE" --seed "$SIZE" --frag-rate 0.2 \
      --out "$IMG" --truth "images/bench_${SIZE}.truth.json"
fi

export OMPI_MCA_mpi_yield_when_idle=1 OMPI_MCA_btl_vader_single_copy_mechanism=none
[ "$(id -u)" = 0 ] && export OMPI_ALLOW_RUN_AS_ROOT=1 OMPI_ALLOW_RUN_AS_ROOT_CONFIRM=1
MPIRUN="mpirun --oversubscribe --bind-to none"
mkdir -p out bench/results
REPORT=bench/results/demo_$(hostname)_$(date +%Y%m%d_%H%M).txt

bold "== 3. Warm-up run (loads the image into memory so every version starts equal)"
rm -rf out/demo_seq
build/paracarve-seq -q -i "$IMG" -o out/demo_seq > /dev/null

declare -a NAMES TIMES CORES OKS
runv() {  # name cores outdir -- command...
  local name=$1 cores=$2 dir=$3; shift 4
  rm -rf "$dir"
  printf "   running %-34s ... " "$name"
  local t; t=$("$@" -q -i "$IMG" -o "$dir" | sed -n 's/.*"total": \([0-9.]*\).*/\1/p')
  local ok="reference"
  if [ "$dir" != out/demo_seq ]; then
    if python3 tools/compare.py out/demo_seq "$dir" --check-disk > /dev/null; then ok="IDENTICAL"; else ok="MISMATCH"; fi
  fi
  printf "%7.2f s  %s\n" "$t" "$ok"
  NAMES+=("$name"); TIMES+=("$t"); CORES+=("$cores"); OKS+=("$ok")
}

bold "== 4. Runs (image: $IMG)"
runv "Sequential baseline" 1 out/demo_seq -- build/paracarve-seq
python3 tools/eval.py "images/bench_${SIZE}.truth.json" out/demo_seq/report.json | head -1 | sed 's/^/   accuracy vs ground truth: /'
runv "OpenMP, $NCPU threads" "$NCPU" out/demo_omp -- build/paracarve-omp -t "$NCPU"
runv "MPI, $NCPU processes" "$NCPU" out/demo_mpi -- $MPIRUN -np "$NCPU" build/paracarve-mpi
runv "Hybrid, 2 processes x $HALF thread(s)" $(( 2 * HALF )) out/demo_hyb -- env OMP_NUM_THREADS="$HALF" $MPIRUN -np 2 build/paracarve-hybrid

bold "== 5. Result"
{
  echo "ParaCarve demo - $(date) - $(hostname) - $NCPU hardware threads - image ${SIZE} MB"
  printf "%-36s %6s %10s %9s %11s  %s\n" "Version" "Cores" "Time (s)" "Speedup" "Efficiency" "Output"
  for i in "${!NAMES[@]}"; do
    python3 - "${NAMES[$i]}" "${CORES[$i]}" "${TIMES[$i]}" "${TIMES[0]}" "${OKS[$i]}" <<'EOF'
import sys
n, c, t, t0, ok = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]), float(sys.argv[4]), sys.argv[5]
s = t0 / t
print(f"{n:36s} {c:6d} {t:10.2f} {s:8.2f}x {100 * s / c:10.0f}%  {ok}")
EOF
  done
} | tee "$REPORT"
echo "(saved to $REPORT)"
