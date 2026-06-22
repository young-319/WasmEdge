# CI Build Optimization — Design

- **Date:** 2026-06-22
- **Status:** Approved (design); ready for implementation planning
- **Goal:** Make per-PR CI finish faster **without removing any build/test coverage**.
- **Scope:** GitHub Actions workflows under `.github/workflows/` and the Docker
  image / dependency-install scripts they consume.

## 1. Background & objective

WasmEdge is a **public** repository running on **GitHub-hosted standard runners**.
This determines what "billing cost" means here:

- Standard runners (Linux, Windows, **and** macOS) are **free with no quota** for
  public repositories. Only *larger* runners are billed — and this repo uses
  **none** (every `runs-on` is a standard label: `ubuntu-latest`,
  `ubuntu-24.04-arm`, `macos-14/15`, `windows-2025`).
- The `/timing` billable API returns `{}` for these runs, confirming **the direct
  GitHub Actions $ bill is already ~$0.**

Therefore the achievable win is **wall-clock speed** (faster contributor feedback
and less pressure on the shared macOS concurrency pool), achieved by the user's
own guiding principle: **build invariant inputs once and consume them as immutable
artifacts; compute only the per-PR delta in-line.**

## 2. Measured baseline (real `gh` run timings, June 2026)

`build.yml` core build (most recent populated `master` run), longest poles:

| min | job | cost driver |
|----:|-----|-------------|
| **37** | macOS 15 (x86_64) | `brew install llvm/grpc` + **`lld --build-from-source`** (cache miss) + WasmEdge compile |
| 23 | Windows-MSVC | downloads LLVM zip, no compiler cache |
| 18 | Windows | same |
| 16 | macOS 14 (arm64) | faster (lld cache **hit** this run — shows eviction variance) |
| 13–16 | Ubuntu ×8 (clang/gcc × Debug/Release/coverage) | deps pre-baked in image; **WasmEdge's own compile** is the cost |
| 16 | Alpine (static) | |
| **3–4** | **manylinux x86_64 / aarch64** | **proof the pre-baked-image model works** |

Image pipeline (`docker.yml`, weekly + on `utils/docker/**`): manylinux x86_64
**131 min**, aarch64 **97 min** (both **native**), Ubuntu base 79, Alpine 46.
Other macOS jobs: IWYU 11 min, wasi-testsuite 3 min.

**Two facts drive the design:**

1. **macOS x86_64 at 37 min is the hard floor** on every core PR. Nothing else
   matters until it drops.
2. **manylinux at 3–4 min proves the container model** — Linux deps (ffmpeg,
   OpenCV, OpenSSL, LLVM, PyTorch, …) are already compiled once into
   `wasmedge/wasmedge:*-plugins-deps` images and merely *pulled* per PR.

## 3. In-scope workstreams

All workstreams are registry-agnostic (images stay on Docker Hub) and remove
**zero** coverage.

### W3 — Compiler cache (`sccache`) on all build jobs

The deps are pre-baked, but **WasmEdge's own object files are recompiled from
scratch every run** on every platform. Wrap the compile with `sccache`:

- Set `CMAKE_C_COMPILER_LAUNCHER=sccache` and `CMAKE_CXX_COMPILER_LAUNCHER=sccache`
  (and the MSVC equivalent) in each build job.
- Backend: GitHub Actions cache (`SCCACHE_GHA_ENABLED=true`,
  `ACTIONS_CACHE_URL`/`ACTIONS_RUNTIME_TOKEN` are injected automatically, including
  into container jobs).
- **Interface:** purely environment + a `mozilla-actions/sccache-action` setup
  step per job; no change to what is built or tested.

Folded-in same-pattern caching wins (no new infra):

- **Windows LLVM zip cache in the *core* builds.** `reusable-build-on-windows.yml`
  and `reusable-build-on-windows-msvc.yml` re-download the pinned LLVM zip every
  run; `build-extensions.yml:170` already caches it with `actions/cache`. Copy that
  pattern into the core Windows builds.
- **Android NDK cache.** `reusable-build-on-android.yml` re-downloads NDK r23b each
  run; cache it by pinned version.

**Why first:** lowest risk, no new infrastructure, broad immediate effect, and it
becomes the measurement harness for W2.

**Expected impact:** PRs touching a handful of files recompile only the changed
translation units and restore the rest from `master`'s cache — largest effect on
the Ubuntu ×8 (13–16 min) and Windows (18–23 min) jobs. Manylinux (3–4 min) gains
little, which is fine.

### W2 — macOS Homebrew bottle for the from-source formula ("local-brew repo")

macOS runners cannot use Linux containers, so the container model does not apply.
The 37-min critical path is dominated by **`brew install --build-from-source` of
`lld`** from the `WasmEdge/llvm` tap (`reusable-build-on-macos.yml:79–99` caches
the resulting keg, but the 10 GB / 7-day cache eviction causes the 37-vs-16-min
variance we measured).

- **Pre-generate a bottle** for the tap formula(s) that currently build from source
  (start with **`lld` only** — the measured cause).
- Host bottles via the tap's `root_url` (GitHub Releases on the tap repo).
- CI `brew install` then always pulls a prebuilt binary instead of compiling.
- **Graceful fallback:** if a bottle is absent for a given macOS major/arch, the
  current `--build-from-source` path still runs — no hard failure.
- **Interface:** the consuming workflow keeps calling `brew install`; only the tap
  gains prebuilt bottles. `llvm`/`grpc` are **not** bottled initially (already
  prebuilt bottles); revisit only if post-W3 measurement shows them as a
  bottleneck.

**Expected impact:** removes the from-source `lld` build and the cache-eviction
variance → macOS x86_64 should drop from ~37 min toward the arm64-warm figure
(~16 min) before W3, and lower after W3 trims the WasmEdge compile.

## 4. Optional add-on

### W4 — Image smoke-test (reliability only)

Run a minimal WasmEdge build *inside* each freshly built image (`docker.yml`)
before it is promoted to the consumed tag, so a broken weekly image never reaches
PR builds. This is a **reliability** improvement, not a speed one; the image
pipeline is weekly-amortized. Promote to in-scope only if the team wants it.

## 5. Explicitly discarded (with reasons, so they are not re-litigated)

- **GHCR registry migration (former W1) — DROPPED.** On GitHub-hosted runners,
  Docker Hub's anonymous pull-rate limits are waived for public images via
  GitHub's partnership, and GHCR is **not** measurably faster to pull. The only
  remaining rationale would be cutting a Docker Hub **org bill** — and the
  `wasmedge` Docker Hub org is on the **free** plan, so there is no bill to cut.
  Net benefit ≈ zero; net risk (migration, external-user breakage) > 0.
- **ARM-native image/build runners (former W4 headline) — MOOT.** Every aarch64
  job is **already native** on `ubuntu-24.04-arm` (`docker.yml:258`,
  `build.yml:119`/`:153`, `reusable-build-extensions.yml:211`, `test-installers.yml`).
  The only QEMU emulation is `riscv64` and `s390x`, which is **unavoidable** (no
  native GitHub runners exist for those architectures).
- **Pre-baking ffmpeg/OpenCV/LLVM for Linux — ALREADY DONE.** These are compiled
  once into `wasmedge/wasmedge:*-plugins-deps` at image-build time and only pulled
  per PR; manylinux's 3–4 min per-PR time confirms it.
- **Dropping/merging matrix jobs or moving checks off the PR path — OUT OF SCOPE**
  by requirement (keep 100% coverage).

## 6. Cache-key & invalidation strategy

- **sccache:** `restore-keys` fall back from an exact key (incl. source-tree hash)
  to a per-`(OS, arch, compiler, build_type)` prefix, so a PR reuses `master`'s
  objects and recompiles only changed files. Caveat (documented, not relied upon):
  10 GB repo-wide cache budget, LRU + 7-day eviction; **fork PRs get read-only
  cache access** (they read `master`'s cache but never populate it). sccache is a
  best-effort speedup, not a guarantee — the durable win is W2.
- **Windows LLVM zip / Android NDK caches:** keyed on the pinned
  version/URL hash; invalidated only when the pin changes.
- **macOS bottles:** keyed on formula version + macOS major + arch; rebuilt only
  when the tap formula/version changes.

## 7. Rollout & measurement

Land each workstream independently and measure the delta on a sample PR with the
same `gh run view --json jobs` duration query used for the baseline; record results
back into this document.

1. **W3** (sccache + Windows LLVM zip cache + Android NDK cache).
2. **W2** (macOS `lld` bottle).
3. **W4** (image smoke-test) — only if adopted.

A change is kept only if measurement shows it helps and breaks nothing.

## 8. Risks & mitigations

| Risk | Mitigation |
|------|------------|
| sccache low hit-rate (fork PRs read-only; eviction churn across ~18 variants) | Framed as best-effort; durable win is W2; per-variant keys avoid cross-contamination |
| sccache misbehavior on MSVC / breaks a build | Land per-job behind the launcher env; easy to disable per job; CI proves correctness before merge |
| Bottle `root_url` / hosting misconfig | Fallback to existing `--build-from-source` path if bottle missing — no hard failure |
| Bottle ABI/macOS-version drift | Key bottles on macOS major + arch; rebuild on formula/version bump |
| Maintainer prerequisites unmet | See §9 — list exact access/permissions to confirm before W2 |

## 9. Prerequisites to confirm with maintainers (W2)

- Write access to the `WasmEdge/llvm` tap repo to publish bottles and set
  `root_url` (GitHub Releases on that repo).
- Agreement on which macOS majors/arches to bottle (match the runner labels:
  `macos-15-intel` x86_64, `macos-14` arm64).

## 10. Out of scope

No dropping/merging matrix jobs; no moving checks off the PR path; no changes to
what is built or tested; no registry migration; no changes to the unavoidable
`riscv64`/`s390x` QEMU jobs. Pure speed/reliability with full coverage preserved.
