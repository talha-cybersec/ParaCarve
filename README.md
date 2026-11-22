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
| `seq` | — | Sequential baseline and correctness reference |
| `omp` | Shared memory (OpenMP) | Chunked scan with overlap + ownership rule; parallel validation and gap carving; schedule/chunk study |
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

Team laptops: Intel Core i5 (7th gen, 4 hardware threads) with NVIDIA GeForce 920MX; MPI runs on up to 3 team laptops over a local network, or several ranks on one laptop. Test images: 0.5–8 GB.

## Build (planned)

Requirements: Linux (Ubuntu or WSL2), GCC ≥ 9 with OpenMP, OpenMPI, CUDA Toolkit (for `cuda`), Make, Python 3 (for image generation and plots).

```bash
sudo apt install build-essential libopenmpi-dev openmpi-bin python3
make            # builds seq, omp, pipeline, mpi
make test       # checks every version against the sequential output
```

Example (planned CLI):

```bash
./paracarve-omp -t 8 -i images/test16g.dd -o out/
mpirun -np 4 ./paracarve-mpi -i images/test16g.dd -o out/
```

## Test data and ethics

Only synthetic disk images we generate from public, freely licensed files, plus public forensic research datasets (DFRWS 2006/2007 carving challenges), are used. No real person's device or private data is examined. Disk images and recovered files are **not committed** to this repository (see `.gitignore`).

## Workflow

See [CONTRIBUTING.md](CONTRIBUTING.md) for the branch and tag strategy.

| Phase | Tag | Status |
|---|---|---|
| Phase 0 — Scope & Strategy | `phase-0` | ✅ submitted |
| Next phases | `phase-1`, … | — |
