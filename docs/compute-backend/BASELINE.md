# Compute backend: baseline

Every benchmark and G-code comparison for the compute backend is measured against this upstream commit.

| | |
|---|---|
| Upstream | `https://github.com/OrcaSlicer/OrcaSlicer` (remote `upstream`) |
| Branch | `main` |
| Commit | `f939e2b1eb0e2063873d3f60f62ddb4baf694255` (also in `BASELINE_SHA.txt`) |
| Commit date | 2026-12-06 22:47 +0800 |
| Commit subject | feat: Show printer web interfaces in the Device sidebar (#18028) |
| Version in `version.inc` | `2.6.0-dev` |
| Recorded | 2026-12-06 |
| Working branch | `feature/compute-backend`, created from this commit |

## Release state at the baseline

The handoff lists `v2.4.2` as the latest stable release and `v2.5.0-alpha` as the latest pre-release. That is out of date. The upstream tags on 2026-12-06 are:

`v2.4.2`, `v2.5.0-alpha`, `v2.5.0-beta`, `v2.5.0-rc`, `v2.5.0`, `v2.5.1`, `v2.5.2`, `v2.5.3`

`main` is `2.6.0-dev`, so it is past the whole 2.5 series. The features the handoff attributes to 2.5 (Python slicing-pipeline plugins, multithreaded clipping, the marching-squares Gyroid branch) are all in the baseline.

## Remotes

- `origin` is the development fork. `upstream` is `OrcaSlicer/OrcaSlicer`.
- Upstream `main` moved on after the baseline was taken. The baseline stays at `f939e2b1` until a deliberate rebase, and the corpus is re-run after each rebase.

## Baseline binary

Built by GitHub Actions in the fork from this commit's sources. See "Build" in `NOTES.md`.
