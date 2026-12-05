# ParaCarve

**A hybrid-parallel forensic file carver with fragmented-file recovery (C · OpenMP · MPI)**

Parallel and Distributed Computing — Section A, Air University
Instructor: Muhammad Ahmad Nawaz

| Member | Reg. No. | Role |
|---|---|---|
| Muhammad Talha | 241547 | **Team Lead** — architecture, MPI / hybrid versions, integration, releases |
| Muhammad Ali | 241499 | OpenMP scanner, scheduling study, pipeline version |
| Haseeb Ahsan | 241577 | Signatures & validators, gap carving, image generator, benchmarks |

---

## What it does

ParaCarve recovers deleted files from raw disk images when file-system metadata is missing, by finding file signatures directly in the raw bytes and validating what lies between them. Beyond a basic header/footer carver, it:

- scans for **all file types in one pass** using an Aho–Corasick multi-pattern automaton;
- **validates** every candidate structurally (JPEG markers, PNG chunk CRC32, ZIP directory checks) to cut false positives;
- recovers **two-fragment files** with bifragment gap carving (Garfinkel, 2007);
- hashes every recovered file with **SHA-256** and writes a JSON/HTML forensic report with a per-block **entropy map**.

Initial file types: JPEG, PNG, GIF, PDF, ZIP (incl. DOCX/XLSX/PPTX).

## Parallel versions

| Version | Paradigm | Idea |
|---|---|---|
| `seq` ✅ | — | Sequential baseline and correctness reference |
| `omp` ✅ | Shared memory (OpenMP) | Chunked scan with overlap + ownership rule; parallel validation and gap carving; schedule/chunk study |
| `pipeline` | Task parallelism | Reader → Scanner → Validator → Extractor/Hasher with bounded queues (overlaps I/O and compute) |
| `mpi` | Distributed memory (MPI) | Byte-range decomposition + MPI-IO; master–worker task farm for validation/gap carving |
| `hybrid` | MPI + OpenMP | One rank per node, OpenMP threads inside |
| `cuda` | GPU (CUDA) | Parallel Failureless Aho–Corasick + entropy kernel |

**Correctness rule:** every parallel version must recover exactly the same files (same offsets and SHA-256 hashes) as `seq` on every test image.

## Repository layout

```
src/common/      signature DB, Aho–Corasick, validators, SHA-256, report
src/seq/         sequential baseline
src/omp/         OpenMP version
src/pipeline/    pipeline version
src/mpi/         MPI and hybrid versions
src/cuda/        CUDA GPU version
tools/imagegen/  synthetic disk-image generator + ground-truth manifest
bench/           benchmark scripts, raw results, plots
tests/           correctness tests (parallel == sequential)
docs/            phase reports (docs/phase0 = Scope Pack)
```

## Target hardware

Team laptops: Intel Core i5 (7th gen) with NVIDIA GeForce 920MX; MPI runs on up to 3 team laptops over a local network, or several ranks on one laptop. Test images: 0.25–8 GB.

## Build and run

### 1. Requirements

Linux (Ubuntu 22.04/24.04) or **WSL2 on Windows**:

```bash
sudo apt update
sudo apt install build-essential git python3 python3-numpy python3-pil python3-reportlab python3-matplotlib
```

(Later phases also need `libopenmpi-dev openmpi-bin` and the CUDA Toolkit.)

### 2. Build

```bash
git clone https://github.com/talha-cybersec/ParaCarve.git
cd ParaCarve
make            # -> build/paracarve-seq and build/paracarve-omp
make test       # 64 MB test image: 100 % precision/recall, OpenMP == sequential
```

### 3. Make a test disk image

```bash
python3 tools/imagegen/imagegen.py --size-mb 512 --seed 1 --frag-rate 0.2 \
        --out images/test512.dd --truth images/test512.truth.json
```

`--frag-rate` = fraction of JPEG/PNG files split into two fragments. The first run also builds a cached pool of 200 synthetic files (~1 minute).

### 4. Carve it

```bash
./build/paracarve-seq -i images/test512.dd -o out/test512
```

| Option | Meaning |
|---|---|
| `-i IMAGE` | raw (dd) disk image to carve |
| `-o OUTDIR` | output folder (default `out`) |
| `-n` | do not write recovered files (hash + report only) |
| `-G` | disable bifragment gap carving |
| `-b BLOCK` | block size in bytes (default 4096) |
| `-q` | quiet: print only the machine-readable `PC_TIMING` line |

Output: recovered files in `OUTDIR/<type>/<offset>.<ext>`, `OUTDIR/report.json` (every file with offset, fragments, length, SHA-256; statistics; per-stage timings) and `OUTDIR/entropy.bin` (one byte per 4 KiB block, entropy × 255/8).

### 4b. Carve it in parallel (OpenMP)

```bash
./build/paracarve-omp -t 4 -i images/test512.dd -o out/test512_omp
python3 tools/compare.py out/test512 out/test512_omp --check-disk   # must print IDENTICAL
```

| Option | Meaning |
|---|---|
| `-t N` | number of threads (default: all cores / `OMP_NUM_THREADS`) |
| `-s static\|dynamic\|guided` | schedule for the validate / gap-carving / extract loops (default `dynamic`) |
| `-c CHUNK` | chunk size for that schedule (default 1; 0 = OpenMP default) |
| `-g cand\|config` | gap carving: one task per candidate (default), or the configurations of each candidate shared by all threads |
| `-C MIB` | scan chunk size in MiB (default 8) |
| `-L` | gap carving in image order instead of most-expensive-first |
| `-n -G -b -q` | as for `paracarve-seq` |

The OpenMP version produces exactly the same files, offsets, fragments, SHA-256 hashes and entropy map as the sequential version, for any thread count and any of the options above.

### 5. Score against ground truth

```bash
python3 tools/eval.py images/test512.truth.json out/test512/report.json
```

### 6. Reproduce the timings

```bash
bench/run_baseline.sh my-laptop 256 512 1024 2048     # RUNS=5 by default
python3 bench/plot_baseline.py bench/results/my-laptop

bench/run_scaling.sh my-laptop 512 1024 2048          # seq vs OpenMP, 1-4 threads (THREADS=...)
python3 bench/plot_scaling.py bench/results/my-laptop  # speedup / efficiency tables + figures
bench/run_strategies.sh my-laptop 1024 2              # scheduling / load-balancing study
```

## How the sequential carver works

1. **Scan**: one Aho–Corasick automaton holds all signatures; every byte of the image costs one table lookup.
2. **Pair**: headers become candidates; PDF headers are paired with following `%%EOF` footers.
3. **Validate**: each candidate's structure is walked from its header. JPEGs are validated by **actually decoding the Huffman data** (baseline and progressive), PNGs by checking **every chunk CRC-32**, GIF/ZIP/PDF by their block / directory / xref structure.
4. **Gap carving**: a JPEG/PNG that was valid up to some point and then broke is assumed split in two; split points (block boundaries before the error) and gap sizes are tried until the reassembled file validates.
5. **Filter**: detections inside an already-recovered file are dropped.
6. **Extract**: SHA-256 of each file, file written to disk.
7. **Entropy**: Shannon entropy of every 4 KiB block (flags compressed/encrypted regions).
8. **Report**: JSON report.

## Test data and ethics

Only synthetic disk images we generate from public, freely licensed files, plus public forensic research datasets (DFRWS 2006/2007 carving challenges), are used. No real person's device or private data is examined. Disk images and recovered files are **not committed** to this repository (see `.gitignore`).

## Workflow

See [CONTRIBUTING.md](CONTRIBUTING.md) for the branch and tag strategy.

| Phase | Tag | Status |
|---|---|---|
| Phase 0 — Scope & Strategy | `phase-0` | ✅ submitted |
| Phase 1 — Sequential Baseline | `phase-1` | ✅ submitted |
| Phase 2 — First parallel implementation (OpenMP) | `phase-2` | ✅ submitted |
| Phase 3 — Distributed / hybrid versions | `phase-3` | — |
