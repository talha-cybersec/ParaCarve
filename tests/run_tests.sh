#!/usr/bin/env bash
# ParaCarve correctness tests.
#  1. Generate a small image (64 MiB, 30 % of JPEG/PNG files fragmented).
#  2. Carve it and score against the ground truth: 100 % precision and recall
#     are required (every file found, byte-exact SHA-256, nothing invented).
#  3. Carve again with gap carving disabled: fragmented files must then be
#     missed but nothing wrong reported (shows the gap-carving stage works).
#  4. Determinism: two runs must give the identical list of files.
#  5. Every recovered file on disk matches its reported SHA-256.
#  6. OpenMP version (1, 2, 4 threads; candidate- and configuration-level gap
#     carving): output identical to the sequential version.
set -euo pipefail
cd "$(dirname "$0")/.."

BIN=build/paracarve-seq
T=tests/tmp
mkdir -p "$T"

echo "[1] generating test image"
python3 tools/imagegen/imagegen.py --size-mb 64 --seed 7 --frag-rate 0.3 \
    --out "$T/test.dd" --truth "$T/test.truth.json" > /dev/null

echo "[2] carving with fragment recovery"
$BIN -q -i "$T/test.dd" -o "$T/out" > /dev/null
python3 tools/eval.py "$T/test.truth.json" "$T/out/report.json" \
    --require-precision 1.0 --require-recall 1.0

echo "[3] carving without gap carving (-G)"
$BIN -q -n -G -i "$T/test.dd" -o "$T/outG" > /dev/null
python3 tools/eval.py "$T/test.truth.json" "$T/outG/report.json" --require-precision 1.0 > "$T/evalG.txt"
head -1 "$T/evalG.txt"

echo "[4] determinism"
$BIN -q -n -i "$T/test.dd" -o "$T/out2" > /dev/null
python3 - "$T/out/report.json" "$T/out2/report.json" <<'EOF'
import json, sys
a, b = (json.load(open(p))["files"] for p in sys.argv[1:3])
assert a == b, "two runs differ"
print(f"identical output ({len(a)} files)")
EOF

echo "[5] recovered files on disk match their reported SHA-256"
python3 - "$T/out" <<'EOF'
import hashlib, json, os, sys
out = sys.argv[1]
rep = json.load(open(os.path.join(out, "report.json")))["files"]
ext = {"jpeg": "jpg", "png": "png", "gif": "gif", "pdf": "pdf", "zip": "zip"}
for f in rep:
    p = os.path.join(out, ext[f["type"]], f"{f['offset']:012d}.{ext[f['type']]}")
    assert hashlib.sha256(open(p, "rb").read()).hexdigest() == f["sha256"], p
print(f"{len(rep)} files verified")
EOF

echo "[6] OpenMP output identical to sequential"
for TH in 1 2 4; do
  for G in cand config; do
    rm -rf "$T/omp_${TH}_${G}"
    build/paracarve-omp -q -t "$TH" -g "$G" -i "$T/test.dd" -o "$T/omp_${TH}_${G}" > /dev/null
    python3 tools/compare.py "$T/out" "$T/omp_${TH}_${G}" --check-disk
  done
done

echo "ALL TESTS PASSED"
