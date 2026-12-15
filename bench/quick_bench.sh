#!/usr/bin/env bash
set -e
cd "$(dirname "$0")/.."
SIZE=${1:-1024}
IMG=images/bench_${SIZE}.dd
[ -f "$IMG" ] || { echo "missing $IMG (run: bash setup.sh)"; exit 1; }
export OMPI_MCA_mpi_yield_when_idle=1 OMPI_MCA_btl_vader_single_copy_mechanism=none
if [ "$(id -u)" -eq 0 ]; then export OMPI_ALLOW_RUN_AS_ROOT=1 OMPI_ALLOW_RUN_AS_ROOT_CONFIRM=1; fi
NP=$(nproc)
OUT=out/quick
rm -rf "$OUT"; mkdir -p "$OUT" bench/results
MPIRUN="mpirun --oversubscribe --bind-to none"
RES=bench/results/quick_$(hostname)_$(date +%Y%m%d_%H%M).txt

echo "Loading the ${SIZE} MB image into memory and warming up..."
cat "$IMG" > /dev/null
build/paracarve-seq -q -n -i "$IMG" -o "$OUT/warm" > /dev/null

run() {
  local tag=$1 label=$2 workers=$3; shift 3
  local line t
  line=$("$@" -q -n -i "$IMG" -o "$OUT/$tag" | grep '^PC_TIMING')
  t=$(python3 -c "import json,sys; print(json.loads(sys.argv[1].split(' ',1)[1])['total'])" "$line")
  echo "$tag|$label|$workers|$t" >> "$OUT/times.txt"
  printf "  %-34s %8.2f s\n" "$label" "$t"
}

echo "Running each version once (no files written, image in memory):"
run seq "Sequential" 1 build/paracarve-seq
run omp2 "OpenMP, 2 threads" 2 build/paracarve-omp -t 2
run omp$NP "OpenMP, $NP threads" "$NP" build/paracarve-omp -t "$NP"
run mpi2 "MPI, 2 processes" 2 $MPIRUN -np 2 build/paracarve-mpi
run mpi$NP "MPI, $NP processes" "$NP" $MPIRUN -np "$NP" build/paracarve-mpi
HT=$(( NP / 2 > 0 ? NP / 2 : 1 ))
OMP_NUM_THREADS=$HT run hyb "Hybrid, 2 processes x $HT threads" $(( 2 * HT )) $MPIRUN -np 2 -x OMP_NUM_THREADS build/paracarve-hybrid

python3 - "$OUT" "$SIZE" "$RES" <<'EOF'
import os, subprocess, sys, socket
out, size, res = sys.argv[1], sys.argv[2], sys.argv[3]
rows = [l.strip().split("|") for l in open(os.path.join(out, "times.txt"))]
seq = float(rows[0][3])
cpu = next((l.split(":", 1)[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")), "?")
lines = [f"ParaCarve quick benchmark - {socket.gethostname()} - {cpu} - {os.cpu_count()} CPU threads - {size} MB image",
         "(no recovered files written, image in memory)", "",
         f"{'Version':34s} {'Workers':>7s} {'Time (s)':>9s} {'Speedup':>8s} {'Efficiency':>10s}  Output"]
for tag, label, w, t in rows:
    t, w = float(t), int(w)
    if tag == "seq":
        ident = "reference"
    else:
        r = subprocess.run([sys.executable, "tools/compare.py", os.path.join(out, "seq"), os.path.join(out, tag)], capture_output=True)
        ident = "IDENTICAL" if r.returncode == 0 else "MISMATCH"
    sp = seq / t
    lines.append(f"{label:34s} {w:7d} {t:9.2f} {sp:7.2f}x {100 * sp / w:9.0f}%  {ident}")
text = "\n".join(lines)
print("\n" + text)
open(res, "w").write(text + "\n")
print(f"\nSaved to {res}")
EOF
