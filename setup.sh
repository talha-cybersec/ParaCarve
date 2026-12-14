#!/usr/bin/env bash
# ParaCarve one-time setup for the live demonstration.
# Works on Debian, Ubuntu, Kali and WSL (Ubuntu/Debian on Windows).
#   bash setup.sh
# 1. installs the packages  2. builds all versions  3. runs the correctness tests
# 4. prepares the 1 GB demo disk image, so the demo itself starts immediately.
set -e
cd "$(dirname "$0")"
SUDO=""
[ "$(id -u)" -ne 0 ] && SUDO="sudo"

echo "== 1/4 Installing packages (needs internet, a few minutes)"
$SUDO apt-get update
$SUDO apt-get install -y build-essential git python3 python3-numpy python3-pil python3-reportlab \
    python3-matplotlib libopenmpi-dev openmpi-bin

chmod +x bench/*.sh tests/*.sh tools/*.py tools/imagegen/*.py 2> /dev/null || true

echo "== 2/4 Building sequential, OpenMP, MPI and hybrid versions"
make

echo "== 3/4 Correctness tests (about 3-5 minutes)"
make test

echo "== 4/4 Preparing the 1 GB demo disk image (first time only, 1-3 minutes)"
mkdir -p images
if [ ! -f images/bench_1024.dd ]; then
  python3 tools/imagegen/imagegen.py --size-mb 1024 --seed 1024 --frag-rate 0.2 \
      --out images/bench_1024.dd --truth images/bench_1024.truth.json
fi

echo
echo "SETUP COMPLETE on $(lscpu 2> /dev/null | sed -n 's/^Model name: *//p' | head -1) ($(nproc) CPU threads)"
echo "Start the live demo with:   bash bench/demo.sh"
