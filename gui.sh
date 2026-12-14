#!/usr/bin/env bash
set -e
cd "$(dirname "$0")"
if [ ! -x build/paracarve-seq ]; then
  echo "Building the programs first (make)..."
  make -s
fi
if ! ls images/bench_*.dd > /dev/null 2>&1; then
  echo "No test disk image yet. Run  bash setup.sh  first, or create one from the dashboard."
fi
exec python3 gui/server.py "$@"
