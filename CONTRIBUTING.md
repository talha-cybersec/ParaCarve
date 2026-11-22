# Branch and tag strategy

## Branches

| Branch | Purpose | Rules |
|---|---|---|
| `main` | Stable, submission-ready code | Protected. Only receives merges from `develop` at the end of a phase. Never commit directly. |
| `develop` | Integration branch | Must always build and pass `make test`. |
| `feature/<topic>` | One branch per task, e.g. `feature/omp-scanner`, `feature/mpi-taskfarm`, `feature/gap-carving`, `feature/imagegen` | Branch from `develop`; merge back via pull request reviewed by another team member. |
| `fix/<topic>` | Bug fixes | Same as feature branches. |

## Tags

- Every phase submission gets an **annotated tag on `main`**: `phase-0`, `phase-1`, `phase-2`, …
- Create with: `git tag -a phase-1 -m "Phase 1 submission" && git push origin phase-1`
- Every benchmark result file records the commit hash it was produced from, so any graded result can be reproduced.

## Typical flow

```bash
git checkout develop && git pull
git checkout -b feature/omp-scanner
# ... work, commit ...
git push -u origin feature/omp-scanner
# open a pull request into develop; a teammate reviews and merges
```

## Commit messages

Short, imperative, prefixed by area: `omp: add guided schedule option`, `mpi: gather candidates with Gatherv`, `bench: add strong-scaling script`.

## Do not commit

Disk images (`*.dd`, `*.img`, `*.raw`, `*.E01`), recovered output, or large datasets. Keep them in `images/` and `out/`, which are ignored.
