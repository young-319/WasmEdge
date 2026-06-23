# CI Build Optimization Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Cut per-PR CI wall-clock time by reusing invariant build inputs — a compiler cache for WasmEdge's own object files, cached toolchain downloads, and a prebuilt macOS `lld` Homebrew bottle — without removing any build/test coverage.

**Architecture:** Three independently-shippable workstreams, landed and measured in order. **W3** adds `sccache` (GitHub Actions cache backend) as a compiler launcher to the heaviest build jobs, plus `actions/cache` for the Windows LLVM zip and Android NDK downloads. **W2** publishes a prebuilt `lld` bottle to the `WasmEdge/llvm` Homebrew tap and makes the macOS build consume it with a graceful fall-back to building from source. **W4** (optional) adds an in-image smoke build to `docker.yml` so a broken weekly image never reaches PRs. Container images stay on Docker Hub.

**Tech Stack:** GitHub Actions (reusable workflows), `sccache` ≥ v0.10.0 with `SCCACHE_GHA_ENABLED`, CMake + Ninja, `mozilla-actions/sccache-action`, `actions/cache@v5`, Homebrew bottles, `gh` CLI for measurement, `actionlint`/PyYAML for local validation.

## Global Constraints

- **Keep 100% coverage.** No matrix job, OS, compiler, or config combination may be removed, merged, or moved off the PR path.
- **Images stay on Docker Hub.** No GHCR migration. Do not touch `riscv64`/`s390x` QEMU jobs.
- **Pin every action to a commit SHA** with a trailing `# vX.Y.Z` comment — the repo convention (e.g. `uses: actions/cache@27d5ce7f107fe9357f9df03efb73ab90386fccae # v5.0.5`). Resolve SHAs with `gh api repos/<owner>/<repo>/git/refs/tags/<tag> -q '.object.sha'`.
- **`sccache` version floor: v0.10.0** — required for the GitHub Actions cache service v2 (older sccache fails with "cache service unavailable").
- **Commits:** Conventional Commits, signed off (`git commit -s`), with trailer `Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>`. DCO requires the sign-off.
- **Canonical sccache job-env block** (referenced by W3 tasks — insert verbatim per task):
  ```yaml
  env:
    SCCACHE_GHA_ENABLED: "true"
    CMAKE_C_COMPILER_LAUNCHER: sccache
    CMAKE_CXX_COMPILER_LAUNCHER: sccache
  ```
- **Canonical sccache setup step** (referenced by W3 tasks — insert immediately after the `actions/checkout` step):
  ```yaml
  - name: Setup sccache
    uses: mozilla-actions/sccache-action@<RESOLVED_SHA> # v0.0.9
    with:
      version: "v0.10.0"
  ```
- **Measurement command** (baseline source-of-truth; `<RUN_ID>` from `gh run list`):
  ```bash
  GH="/c/Program Files/GitHub CLI/gh.exe"
  "$GH" run view <RUN_ID> --repo <owner>/WasmEdge --json jobs \
    -q '.jobs[] | select(.startedAt!=null and .completedAt!=null) | "\((((.completedAt|fromdateiso8601)-(.startedAt|fromdateiso8601))/60)|floor)\t\(.conclusion)\t\(.name)"' \
    | sort -rn
  ```
- **Baseline to beat (minutes), from the spec:** macOS x86_64 **37**, Windows-MSVC **23**, Windows **18**, macOS arm64 **16**, Ubuntu jobs **13–16**, Android **3**, manylinux **3–4**.

---

## Phase 0 — Measurement harness

### Task 0: Establish the test PR and capture a fresh baseline

**Files:**
- None (operational setup only).

**Interfaces:**
- Produces: `<TEST_PR_BRANCH>` (a branch on the work fork) and a recorded baseline timings table appended to this plan's "Measurement log" section (create it at the bottom of this file).

- [ ] **Step 1: Confirm `gh` auth and the target repo**

Run:
```bash
GH="/c/Program Files/GitHub CLI/gh.exe"
"$GH" auth status
git remote -v
```
Expected: logged in; `origin` points at the WasmEdge fork/repo whose Actions you can trigger.

- [ ] **Step 2: Create the measurement-log section**

Append to the end of THIS file:
```markdown
## Measurement log

| date | workstream | job | before (min) | after (min) | run id |
|------|-----------|-----|-------------:|------------:|--------|
```

- [ ] **Step 3: Capture a current baseline for `build.yml`**

Run the Measurement command (Global Constraints) against the most recent populated `build.yml` run. Paste the macOS / Windows / Ubuntu rows into the Measurement log with `workstream = baseline`.

- [ ] **Step 4: Commit the harness**

```bash
git add docs/superpowers/plans/2026-06-22-ci-build-optimization.md
git commit -s -m "docs(ci): add CI optimization measurement log

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

---

## Phase 1 (W3) — Compiler cache + download caches

> Each W3 task changes one reusable workflow, validates YAML, commits, triggers a real run via the test PR, then records the timing delta. A task is "done" only when the changed job still **succeeds** and its duration is recorded.

### Task 1.1: Add sccache to the Ubuntu core build

**Files:**
- Modify: `.github/workflows/reusable-build-on-ubuntu.yml` (job `build_on_ubuntu`, lines 31–33 for `env`, after line 47 for the setup step, configure calls at lines 65/67/102).

**Interfaces:**
- Consumes: nothing.
- Produces: the established "sccache pattern" (setup step + 3 env vars) reused by Tasks 1.2–1.6.

- [ ] **Step 1: Resolve the sccache-action SHA**

```bash
GH="/c/Program Files/GitHub CLI/gh.exe"
"$GH" api repos/mozilla-actions/sccache-action/git/refs/tags/v0.0.9 -q '.object.sha'
```
Expected: a 40-char SHA. Use it as `<RESOLVED_SHA>` below.

- [ ] **Step 2: Add the three sccache env vars to the job env**

In `reusable-build-on-ubuntu.yml`, replace:
```yaml
    env:
      BUILD_TESTS: OFF
```
with:
```yaml
    env:
      BUILD_TESTS: OFF
      SCCACHE_GHA_ENABLED: "true"
      CMAKE_C_COMPILER_LAUNCHER: sccache
      CMAKE_CXX_COMPILER_LAUNCHER: sccache
```

- [ ] **Step 3: Add the sccache setup step after checkout**

Immediately after the `actions/checkout@...` step block (the one ending at line 47, before `- name: Ensure git safe directory`), insert:
```yaml
      - name: Setup sccache
        uses: mozilla-actions/sccache-action@<RESOLVED_SHA> # v0.0.9
        with:
          version: "v0.10.0"
```

- [ ] **Step 4: Validate YAML locally**

Run:
```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-on-ubuntu.yml'))" && echo OK
```
Expected: `OK`. (If `actionlint` is installed, also run `actionlint .github/workflows/reusable-build-on-ubuntu.yml` and expect no output.)

- [ ] **Step 5: Commit**

```bash
git add .github/workflows/reusable-build-on-ubuntu.yml
git commit -s -m "ci(ubuntu): cache compilation with sccache

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 6: Trigger a real run and verify success (cold cache)**

Push the test branch so `build.yml` runs. After it completes:
```bash
GH="/c/Program Files/GitHub CLI/gh.exe"
"$GH" run list --repo <owner>/WasmEdge --workflow build.yml --branch <TEST_PR_BRANCH> --limit 1 --json databaseId
```
Run the Measurement command on that id. Expected: all `Ubuntu / ...` jobs `success`. This run is the **cold** cache (populates it); duration ≈ baseline.

- [ ] **Step 7: Trigger a second run and verify the warm-cache speedup**

Push an empty commit (`git commit -s --allow-empty -m "ci: rerun for warm cache"`), let `build.yml` run again, and re-run the Measurement command. Expected: `Ubuntu / ...` jobs `success` and **faster** than Step 6. Record before/after rows in the Measurement log (`workstream = W3`).

- [ ] **Step 8: Sanity-check the cache is actually used (optional but recommended)**

In the run log of a build step, confirm sccache stats show cache hits (the action prints `sccache --show-stats` at job end; "Cache hits" > 0 on the warm run).

### Task 1.2: Add sccache + LLVM-zip cache to the Windows (clang-cl) build

**Files:**
- Modify: `.github/workflows/reusable-build-on-windows.yml` (job `build_on_windows`, env at lines 21–22, setup after line 31, LLVM download at lines 56–59, configure at line 65).

**Interfaces:**
- Consumes: the sccache pattern from Task 1.1.
- Produces: a reusable "cache the pinned LLVM zip" pattern reused by Task 1.3.

- [ ] **Step 1: Add sccache env vars to the job env**

Replace:
```yaml
    env:
      build_tests: ON
```
with:
```yaml
    env:
      build_tests: ON
      SCCACHE_GHA_ENABLED: "true"
      CMAKE_C_COMPILER_LAUNCHER: sccache
      CMAKE_CXX_COMPILER_LAUNCHER: sccache
```

- [ ] **Step 2: Add the sccache setup step after checkout**

After the `actions/checkout@...` block (ending line 31), insert:
```yaml
      - name: Setup sccache
        uses: mozilla-actions/sccache-action@<RESOLVED_SHA> # v0.0.9
        with:
          version: "v0.10.0"
```

- [ ] **Step 3: Cache the pinned LLVM zip**

After the sccache setup step, insert a cache for the downloaded archive so the `Invoke-WebRequest` is skipped on hits:
```yaml
      - name: Cache LLVM for Windows
        id: cache-llvm
        uses: actions/cache@27d5ce7f107fe9357f9df03efb73ab90386fccae # v5.0.5
        with:
          path: LLVM-21.1.3-win64-MultiThreadedDLL
          key: llvm-21.1.3-windows-2025
```

- [ ] **Step 4: Skip the download on cache hit**

In the `Build WasmEdge` step, wrap the download+extract so it only runs on a cache miss. Replace:
```powershell
          $uri = "https://github.com/WasmEdge/llvm-windows/releases/download/llvmorg-21.1.3/LLVM-21.1.3-win64-MultiThreadedDLL.zip"
          $llvm = "LLVM-21.1.3-win64-MultiThreadedDLL.zip"
          Invoke-WebRequest -Uri $uri -HttpVersion 2.0 -OutFile $llvm
          Expand-Archive -Path $llvm
```
with:
```powershell
          if (-not (Test-Path "LLVM-21.1.3-win64-MultiThreadedDLL")) {
            $uri = "https://github.com/WasmEdge/llvm-windows/releases/download/llvmorg-21.1.3/LLVM-21.1.3-win64-MultiThreadedDLL.zip"
            $llvm = "LLVM-21.1.3-win64-MultiThreadedDLL.zip"
            Invoke-WebRequest -Uri $uri -HttpVersion 2.0 -OutFile $llvm
            Expand-Archive -Path $llvm
          }
```
(The `$llvm_dir`, `$Env:CC`/`$Env:CXX`, and `cmake` lines that follow are unchanged. `CMAKE_CXX_COMPILER_LAUNCHER=sccache` from the job env applies to the Ninja build automatically.)

- [ ] **Step 5: Validate YAML locally**

```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-on-windows.yml'))" && echo OK
```
Expected: `OK`.

- [ ] **Step 6: Commit**

```bash
git add .github/workflows/reusable-build-on-windows.yml
git commit -s -m "ci(windows): cache LLVM zip and compilation with sccache

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 7: Cold then warm run, verify success and speedup**

Push; wait for `build.yml`. Verify `Windows / Build on Windows Server 2025` is `success` on both the cold (cache-populating) and warm runs, and faster on warm. Record before/after in the Measurement log.

### Task 1.3: Add sccache + LLVM-zip cache to the Windows MSVC build

**Files:**
- Modify: `.github/workflows/reusable-build-on-windows-msvc.yml` (job `build_on_windows`, env lines 21–22, setup after line 31, LLVM download lines 52–55, configure line 58).

**Interfaces:**
- Consumes: the sccache pattern (Task 1.1) and the LLVM-zip cache pattern (Task 1.2).

- [ ] **Step 1: Add sccache env vars to the job env**

Replace:
```yaml
    env:
      build_tests: ON
```
with:
```yaml
    env:
      build_tests: ON
      SCCACHE_GHA_ENABLED: "true"
      CMAKE_C_COMPILER_LAUNCHER: sccache
      CMAKE_CXX_COMPILER_LAUNCHER: sccache
```

- [ ] **Step 2: Add the sccache setup step after checkout**

After the `actions/checkout@...` block (ending line 31), insert:
```yaml
      - name: Setup sccache
        uses: mozilla-actions/sccache-action@<RESOLVED_SHA> # v0.0.9
        with:
          version: "v0.10.0"
```

- [ ] **Step 3: Cache the pinned LLVM zip**

After the sccache setup step, insert:
```yaml
      - name: Cache LLVM for Windows
        id: cache-llvm
        uses: actions/cache@27d5ce7f107fe9357f9df03efb73ab90386fccae # v5.0.5
        with:
          path: LLVM-21.1.3-win64-MultiThreadedDLL
          key: llvm-21.1.3-windows-2025-msvc
```

- [ ] **Step 4: Skip the download on cache hit**

In the `Build WasmEdge` step, replace:
```powershell
          $uri = "https://github.com/WasmEdge/llvm-windows/releases/download/llvmorg-21.1.3/LLVM-21.1.3-win64-MultiThreadedDLL.zip"
          $llvm = "LLVM-21.1.3-win64-MultiThreadedDLL.zip"
          Invoke-WebRequest -Uri $uri -HttpVersion 2.0 -OutFile $llvm
          Expand-Archive -Path $llvm
```
with:
```powershell
          if (-not (Test-Path "LLVM-21.1.3-win64-MultiThreadedDLL")) {
            $uri = "https://github.com/WasmEdge/llvm-windows/releases/download/llvmorg-21.1.3/LLVM-21.1.3-win64-MultiThreadedDLL.zip"
            $llvm = "LLVM-21.1.3-win64-MultiThreadedDLL.zip"
            Invoke-WebRequest -Uri $uri -HttpVersion 2.0 -OutFile $llvm
            Expand-Archive -Path $llvm
          }
```

- [ ] **Step 5: Validate YAML locally**

```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-on-windows-msvc.yml'))" && echo OK
```
Expected: `OK`.

- [ ] **Step 6: Commit**

```bash
git add .github/workflows/reusable-build-on-windows-msvc.yml
git commit -s -m "ci(windows-msvc): cache LLVM zip and compilation with sccache

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 7: Cold then warm run, verify success and speedup**

Push; wait for `build.yml`. Verify `Windows-MSVC / Build on Windows Server 2025` `success` cold + warm and faster on warm. Record in the Measurement log.

- [ ] **Step 8: If the warm run shows no MSVC cache hits, embed debug info**

Check the job's `sccache --show-stats`. If "Cache hits" is 0 and stats report "non-cacheable" due to PDB/`/Zi`, add `-DCMAKE_POLICY_DEFAULT_CMP0141=NEW -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded` to the `cmake -Bbuild ...` line (line 58), commit, and re-run. (Skip this step if hits are already > 0.)

### Task 1.4: Add sccache to the macOS build

**Files:**
- Modify: `.github/workflows/reusable-build-on-macos.yml` (job `build_on_macos`, env lines 28–30, setup after line 39, configure at line 113).

**Interfaces:**
- Consumes: the sccache pattern (Task 1.1).
- Produces: the macOS job that Task 2.3 later modifies for bottle consumption.

- [ ] **Step 1: Add sccache env vars to the job env**

Replace:
```yaml
    env:
      BUILD_TESTS: ON
      BUILD_TYPE: Debug
```
with:
```yaml
    env:
      BUILD_TESTS: ON
      BUILD_TYPE: Debug
      SCCACHE_GHA_ENABLED: "true"
      CMAKE_C_COMPILER_LAUNCHER: sccache
      CMAKE_CXX_COMPILER_LAUNCHER: sccache
```

- [ ] **Step 2: Add the sccache setup step after checkout**

After the `actions/checkout@...` block (ending line 39), insert:
```yaml
      - name: Setup sccache
        uses: mozilla-actions/sccache-action@<RESOLVED_SHA> # v0.0.9
        with:
          version: "v0.10.0"
```
(No cmake change needed — the `Build WasmEdge` step uses Ninja and the launcher env applies.)

- [ ] **Step 3: Validate YAML locally**

```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-on-macos.yml'))" && echo OK
```
Expected: `OK`.

- [ ] **Step 4: Commit**

```bash
git add .github/workflows/reusable-build-on-macos.yml
git commit -s -m "ci(macos): cache compilation with sccache

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 5: Cold then warm run, verify success and speedup**

Push; wait for `build.yml`. Verify both `macOS / MacOS 15 (x86_64)` and `macOS / MacOS 14 (arm64)` are `success` cold + warm and faster on warm. Record in the Measurement log. (This is the sccache portion of the macOS critical path; the from-source `lld` portion is addressed in W2.)

### Task 1.5: Cache the Android NDK and CMake downloads

**Files:**
- Modify: `.github/workflows/reusable-build-on-android.yml` (job `build_on_android`, container, `Install dependency` step lines 34–43).

**Interfaces:**
- Consumes: nothing (no sccache — Android build is short; this only removes the re-download).

- [ ] **Step 1: Add a cache for the NDK and CMake tarballs after checkout**

After the `actions/checkout@...` block (ending line 33), insert:
```yaml
      - name: Cache Android NDK and CMake
        id: cache-android
        uses: actions/cache@27d5ce7f107fe9357f9df03efb73ab90386fccae # v5.0.5
        with:
          path: |
            cmake-3.22.2-linux-x86_64.tar.gz
            android-ndk-r23b-linux.zip
          key: android-ndk-r23b-cmake-3.22.2
```

- [ ] **Step 2: Download only on cache miss**

In the `Install dependency` step, replace:
```bash
          curl -sLO https://github.com/Kitware/CMake/releases/download/v3.22.2/cmake-3.22.2-linux-x86_64.tar.gz
          tar -zxf cmake-3.22.2-linux-x86_64.tar.gz
          cp -r cmake-3.22.2-linux-x86_64/bin /usr/local
          cp -r cmake-3.22.2-linux-x86_64/share /usr/local
          curl -sLO https://dl.google.com/android/repository/android-ndk-r23b-linux.zip
          unzip -q android-ndk-r23b-linux.zip
```
with:
```bash
          [ -f cmake-3.22.2-linux-x86_64.tar.gz ] || curl -sLO https://github.com/Kitware/CMake/releases/download/v3.22.2/cmake-3.22.2-linux-x86_64.tar.gz
          tar -zxf cmake-3.22.2-linux-x86_64.tar.gz
          cp -r cmake-3.22.2-linux-x86_64/bin /usr/local
          cp -r cmake-3.22.2-linux-x86_64/share /usr/local
          [ -f android-ndk-r23b-linux.zip ] || curl -sLO https://dl.google.com/android/repository/android-ndk-r23b-linux.zip
          unzip -q android-ndk-r23b-linux.zip
```

- [ ] **Step 3: Validate YAML locally**

```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-on-android.yml'))" && echo OK
```
Expected: `OK`.

- [ ] **Step 4: Commit**

```bash
git add .github/workflows/reusable-build-on-android.yml
git commit -s -m "ci(android): cache NDK and CMake downloads

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 5: Cold then warm run, verify success**

Push; wait for `build.yml`. Verify `Android / Build on Android` `success` on both runs. Record timings (download removal saves ~1–3 min on warm).

### Task 1.6: Roll sccache out to the remaining Linux container builds

**Files (apply the sccache pattern to each compile job):**
- Modify: `.github/workflows/reusable-build-on-fedora.yml`
- Modify: `.github/workflows/reusable-build-on-debian.yml`
- Modify: `.github/workflows/reusable-build-on-debian-static.yml`
- Modify: `.github/workflows/reusable-build-on-alpine-static.yml`
- Modify: `.github/workflows/reusable-build-extensions-on-linux.yml`
- (Skip `reusable-build-on-manylinux.yml`: it is already 3–4 min and builds via `utils/docker/build-manylinux.sh`; see Step 4.)

**Interfaces:**
- Consumes: the sccache pattern (Task 1.1).

- [ ] **Step 1: For each file above, read it and locate the job's `env:` map and the `actions/checkout` step**

Run (per file):
```bash
python -c "import yaml,sys; d=yaml.safe_load(open(sys.argv[1])); print(list(d['jobs']))" .github/workflows/reusable-build-on-fedora.yml
```
Expected: the job name. Inspect where the build runs `cmake`/`cmake --build` (Ninja or Make). Confirm the build uses CMake so `CMAKE_*_COMPILER_LAUNCHER` applies.

- [ ] **Step 2: Add the three sccache env vars to each job's `env:` map**

Insert (merging into any existing `env:`):
```yaml
      SCCACHE_GHA_ENABLED: "true"
      CMAKE_C_COMPILER_LAUNCHER: sccache
      CMAKE_CXX_COMPILER_LAUNCHER: sccache
```

- [ ] **Step 3: Add the sccache setup step after that job's `actions/checkout` step**

```yaml
      - name: Setup sccache
        uses: mozilla-actions/sccache-action@<RESOLVED_SHA> # v0.0.9
        with:
          version: "v0.10.0"
```

- [ ] **Step 4: For Alpine static and any musl/script-driven build, verify sccache binary availability**

Alpine is musl; the action installs the musl sccache automatically. If a job builds through a shell script that resets the environment (e.g. a `docker run` wrapper), pass the three env vars through to that inner process, or skip sccache for that job and note it in the Measurement log as "not cached (script-isolated)". Do **not** leave `CMAKE_CXX_COMPILER_LAUNCHER=sccache` set for a job where `sccache` is not on `PATH` — that breaks the build.

- [ ] **Step 5: Validate every changed file**

```bash
for f in fedora debian debian-static alpine-static; do
  python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-on-$f.yml'))" && echo "$f OK"
done
python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-extensions-on-linux.yml'))" && echo "ext-linux OK"
```
Expected: all `OK`.

- [ ] **Step 6: Commit**

```bash
git add .github/workflows/reusable-build-on-fedora.yml .github/workflows/reusable-build-on-debian.yml .github/workflows/reusable-build-on-debian-static.yml .github/workflows/reusable-build-on-alpine-static.yml .github/workflows/reusable-build-extensions-on-linux.yml
git commit -s -m "ci(linux): cache compilation with sccache across remaining builds

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 7: Cold then warm run, verify each job succeeds**

Push; wait for `build.yml` (and `build-extensions.yml` if the test PR touches a plugin path). Verify Fedora, Debian, Debian(static), Alpine(static), and extension-linux jobs are `success` on both runs. Record warm-cache timings.

### Task 1.7: Record W3 results

**Files:**
- Modify: this plan's Measurement log; optionally `.github/workflows/README.md`.

- [ ] **Step 1: Fill in the Measurement log**

Ensure every W3 job has a `before`/`after`/`run id` row.

- [ ] **Step 2: Add a one-line caching note to the CI README (optional)**

If helpful for contributors, add a sentence under the relevant section of `.github/workflows/README.md` noting that builds use `sccache` warmed from `master` (and that fork PRs read but do not populate the cache). Keep it to one or two sentences.

- [ ] **Step 3: Commit**

```bash
git add docs/superpowers/plans/2026-06-22-ci-build-optimization.md .github/workflows/README.md
git commit -s -m "docs(ci): record W3 sccache timing results

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

---

## Phase 2 (W2) — macOS `lld` Homebrew bottle

> Tasks 2.1–2.2 run **in the `WasmEdge/llvm` tap repository** (a separate repo — requires write access; see spec §9). Task 2.3 runs in **this** repo. Land W3 first so the macOS measurement isolates the bottle's effect.

### Task 2.1: Add a bottle-build workflow to the `WasmEdge/llvm` tap

**Files (in the `WasmEdge/llvm` tap repo):**
- Create: `.github/workflows/build-bottles.yml`

**Interfaces:**
- Produces: bottle archives (`lld--<version>.<macos>.bottle.tar.gz`) published to a GitHub Release on the tap repo, and the `root_url` other steps reference.

- [ ] **Step 1: Determine the formula name and macOS targets**

In the tap repo, confirm the formula path (e.g. `Formula/lld.rb`) and the runner labels to bottle for: `macos-15-intel` (x86_64) and `macos-14` (arm64) — matching the consumer's matrix.

- [ ] **Step 2: Create the bottle-build workflow**

Create `.github/workflows/build-bottles.yml`:
```yaml
name: Build lld bottles
on:
  workflow_dispatch:
  push:
    paths:
      - Formula/lld.rb
permissions:
  contents: write
jobs:
  bottle:
    strategy:
      fail-fast: false
      matrix:
        include:
          - runner: macos-15-intel
          - runner: macos-14
    runs-on: ${{ matrix.runner }}
    steps:
      - uses: actions/checkout@<RESOLVED_SHA> # v6.0.3
      - name: Build the bottle
        run: |
          brew tap WasmEdge/llvm "$(pwd)"
          brew install --build-bottle WasmEdge/llvm/lld
          brew bottle --json --root-url="https://github.com/WasmEdge/llvm/releases/download/lld-bottles" WasmEdge/llvm/lld
      - name: Upload bottle artifacts
        uses: actions/upload-artifact@<RESOLVED_SHA> # v7.0.1
        with:
          name: bottle-${{ matrix.runner }}
          path: |
            *.bottle.tar.gz
            *.bottle.json
```
(Resolve each `<RESOLVED_SHA>` as in Task 1.1.)

- [ ] **Step 3: Validate YAML locally**

```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/build-bottles.yml'))" && echo OK
```
Expected: `OK`.

- [ ] **Step 4: Commit (in the tap repo)**

```bash
git add .github/workflows/build-bottles.yml
git commit -s -m "ci: add lld bottle build workflow

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

### Task 2.2: Publish bottles and wire them into the formula

**Files (in the `WasmEdge/llvm` tap repo):**
- Modify: `Formula/lld.rb` (add/replace the `bottle do ... end` block)

**Interfaces:**
- Consumes: the bottle artifacts from Task 2.1.
- Produces: an `lld` formula that installs from a prebuilt bottle for both macOS targets.

- [ ] **Step 1: Run the bottle workflow**

Trigger `build-bottles.yml` (`workflow_dispatch`). Download the `*.bottle.tar.gz` and `*.bottle.json` artifacts for both runners.

- [ ] **Step 2: Create the release that hosts the bottles**

Create a release/tag `lld-bottles` on the tap repo and upload both `*.bottle.tar.gz` files to it (this matches the `--root-url=.../releases/download/lld-bottles` used in Task 2.1).
```bash
GH="/c/Program Files/GitHub CLI/gh.exe"
"$GH" release create lld-bottles --repo WasmEdge/llvm --title "lld bottles" --notes "Prebuilt lld bottles for CI" *.bottle.tar.gz
```

- [ ] **Step 3: Merge the `bottle do` block into the formula**

Each `*.bottle.json` contains the `sha256` per macOS tag. Add to `Formula/lld.rb` (values copied from the JSON; `cellar :any` and tags as emitted):
```ruby
  bottle do
    root_url "https://github.com/WasmEdge/llvm/releases/download/lld-bottles"
    sha256 cellar: :any, sonoma:   "<SHA256_FROM_x86_64_JSON>"
    sha256 cellar: :any, arm64_sonoma: "<SHA256_FROM_arm64_JSON>"
  end
```
(Use the exact OS tags emitted by `brew bottle` for `macos-15-intel`/`macos-14`; read them from the `.json` rather than guessing.)

- [ ] **Step 4: Verify the bottle installs without compiling**

On a macOS machine/runner:
```bash
brew tap WasmEdge/llvm
brew install WasmEdge/llvm/lld
```
Expected: "Pouring lld--<version>.<tag>.bottle.tar.gz" (a pour, **not** "Building from source").

- [ ] **Step 5: Commit (in the tap repo)**

```bash
git add Formula/lld.rb
git commit -s -m "feat: ship prebuilt lld bottles

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

### Task 2.3: Consume the bottle in the macOS build with graceful fallback

**Files:**
- Modify: `.github/workflows/reusable-build-on-macos.yml` (`Install or link lld and cmake` step, lines 89–99).

**Interfaces:**
- Consumes: the bottled `WasmEdge/llvm/lld` formula from Task 2.2.

- [ ] **Step 1: Prefer the bottle, fall back to source**

Replace the `run:` body of the `Install or link lld and cmake` step:
```bash
          if [ "${CACHE_HIT}" != "true" ]; then
            brew install --build-from-source "${LLD_FORMULA}"
          fi
          brew link "${LLD_KEG}" || true
          brew link cmake || true
```
with:
```bash
          if [ "${CACHE_HIT}" != "true" ]; then
            # Prefer the prebuilt bottle; fall back to building from source
            # if no bottle is published for this macOS/arch.
            brew install "${LLD_FORMULA}" || brew install --build-from-source "${LLD_FORMULA}"
          fi
          brew link "${LLD_KEG}" || true
          brew link cmake || true
```

- [ ] **Step 2: Validate YAML locally**

```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/reusable-build-on-macos.yml'))" && echo OK
```
Expected: `OK`.

- [ ] **Step 3: Commit**

```bash
git add .github/workflows/reusable-build-on-macos.yml
git commit -s -m "ci(macos): install prebuilt lld bottle with source fallback

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 4: Run with a cold cache to force the install path, verify a pour (not a build)**

Push the test branch. In `build.yml`, the `Install or link lld and cmake` step should now **pour** the bottle. Open the step log and confirm "Pouring lld" and the absence of "Building from source". Verify `macOS / MacOS 15 (x86_64)` and `macOS / MacOS 14 (arm64)` `success`.

- [ ] **Step 5: Record the macOS delta**

Run the Measurement command. Record macOS x86_64 before/after (target: well below the 37-min baseline, eliminating the from-source `lld` time and the cache-eviction variance). Append to the Measurement log (`workstream = W2`).

---

## Phase 3 (W4, optional) — Image smoke-test

> **DEFERRED (2026-06-23).** Not implemented. The Step-1 sketch below is insufficient: `utils/docker/docker-bake.alpine-base.hcl` builds a **multi-platform** target (`linux/amd64,linux/arm64`), and multi-platform images cannot be `docker load`ed into the local daemon — so a `docker run` smoke-test cannot reach the freshly-built image without restructuring the bake jobs (`load: true` on PR, single-platform targets only), which only the manylinux/ubuntu targets support. W4 is optional and reliability-only (no per-PR speed effect), so it was deferred rather than shipped half-correct. A proper implementation would smoke-test only the single-platform targets and skip the multi-arch ones.

> Reliability only (prevents a broken weekly image reaching PRs); the image pipeline is weekly-amortized, so this does not change per-PR time. Implement only if adopted.

### Task 3.1: Add an in-image smoke build before publishing

**Files:**
- Modify: `.github/workflows/docker.yml` (the image-build jobs that `Bake and Push`, e.g. `build-ubuntu-images` near line 224 and `build-manylinux-images` near line 282).

**Interfaces:**
- Consumes: the freshly baked image (loaded locally before push).

- [ ] **Step 1: Build a single representative image locally (no push) and smoke-test it**

In the relevant image-build job, before the push-enabled `Bake and Push`, add a step that bakes with `load: true` for one target and runs a minimal WasmEdge configure+build inside it:
```yaml
      - name: Smoke-test the freshly built image
        if: ${{ github.event_name == 'pull_request' }}
        run: |
          docker run --rm -v "$PWD":/src -w /src "wasmedge/wasmedge:${{ matrix.docker_tag }}" \
            bash -lc 'cmake -Bsmoke -GNinja -DWASMEDGE_BUILD_TESTS=OFF . && cmake --build smoke --target wasmedge'
```
(Adjust `matrix.docker_tag` to the job's actual tag variable; for jobs that bake without a per-tag matrix, pick the primary target tag. The intent: fail the job here rather than publish a broken image.)

- [ ] **Step 2: Validate YAML locally**

```bash
python -c "import yaml; yaml.safe_load(open('.github/workflows/docker.yml'))" && echo OK
```
Expected: `OK`.

- [ ] **Step 3: Commit**

```bash
git add .github/workflows/docker.yml
git commit -s -m "ci(docker): smoke-test images before publishing

Co-Authored-By: Claude Opus 4.8 (1M context) <noreply@anthropic.com>"
```

- [ ] **Step 4: Trigger via a `utils/docker/**` change on the test PR and verify**

Touch a `utils/docker/**` file on the test branch so `docker.yml` runs. Verify the smoke-test step runs and the job is `success`. (On `pull_request`, `push` is already disabled by the existing `push: ${{ github.event_name != 'pull_request' }}`, so nothing is published.)

---

## Final self-review checklist (run before opening the integration PR)

- [ ] Every changed build job still appears in CI and **succeeds** (no coverage dropped).
- [ ] Every job that sets `CMAKE_CXX_COMPILER_LAUNCHER=sccache` also has the `Setup sccache` step (no job left with the launcher set but `sccache` missing from `PATH`).
- [ ] All new `uses:` are pinned to a resolved SHA with a `# vX` comment.
- [ ] The Measurement log shows a before/after for macOS, Windows, Windows-MSVC, and Ubuntu.
- [ ] No `riscv64`/`s390x`/GHCR changes were made.
- [ ] `.github/workflows/README.md` updated only if contributor-facing behavior changed.

---

## Measurement log

Four runs on `build.yml`, branch `ci/build-cache-optimization`:
- **baseline** — run `27939530619` (`master`, 2026-06-21), pre-sccache.
- **cold** — run `28000151841` (2026-06-23), first all-green run (carries the MSVC PDB fix). First run that populates the new sccache caches; Windows-MSVC is fully cold (it failed C1041 on every prior run, so never stored a cache).
- **warm** — run `28002296004` (2026-06-23), back-to-back rerun reading the caches `28000151841` stored.
- **warm+fix** — run `28028377975` (2026-06-23), warm rerun carrying the sccache-startup retry mitigation. Supplies the macOS x86_64 warm number that `28002296004` lost to the flake (†).

| job | baseline | cold | warm | run ids (cold / warm) |
|-----|---------:|-----:|-----:|------------------------|
| macOS / MacOS 15 (x86_64) | 37 | 27 | 31† | 28000151841 / 28028377975† |
| Windows-MSVC / Build on Windows Server 2025 | 23 | 26 | 24 | 28000151841 / 28002296004 |
| Windows / Build on Windows Server 2025 | 18 | 18 | 19 | 28000151841 / 28002296004 |
| macOS / MacOS 14 (arm64) | 16 | 13 | 15 | 28000151841 / 28002296004 |
| Ubuntu / ubuntu-24.04 x86_64 (clang++, Release) | 16 | 13 | 13 | 28000151841 / 28002296004 |
| Ubuntu / ubuntu-24.04 x86_64 (g++, Debug) | 13 | 12 | 11 | 28000151841 / 28002296004 |
| Alpine (static) / Build on Alpine (static lib)‡ | 16 | 14 | 9 | 28000151841 / 28002296004 |
| Android / Build on Android‡ | 3 | 3 | 3 | 28000151841 / 28002296004 |
| Manylinux_2_28 / manylinux_2_28 x86_64‡ | 4 | 4 | 4 | 28000151841 / 28002296004 |

**Findings.**
- **Linux compile-bound jobs** (Ubuntu) get a stable **~2–3 min** win from sccache, holding across cold and warm.
- **macOS x86_64** — the headline critical path — runs **27–31 min vs 37 baseline** (cold 27; warm+fix 31; runner-noisy because the remaining time is dominated by the from-source `lld` build, which brew compiles outside sccache). W2's `lld` Homebrew bottle removes that chunk and is the next lever here.
- **Windows-MSVC** 23→26 cold→24 warm: the cache helps once primed, but warm lands ≈ baseline because the `/Z7` embedded-debug-info cost (added to dodge the sccache+PDB C1041 conflict) roughly cancels the cache win. Net ≈ neutral, not a regression.
- **Windows (clang)** stays ≈ flat (compile not the bottleneck; the LLVM-zip cache only shortens download).

† **Reliability flake — fixed and validated.** Routing the compiler through `CMAKE_CXX_COMPILER_LAUNCHER=sccache` made an sccache *server-startup* failure (GHA cache backend briefly unreachable) abort the entire build — it took down macOS x86_64 in warm run `28002296004`. Backend blips *during* compilation are non-fatal (sccache falls back to a cache miss); only server startup is fatal. Fix (commit `141209db7`): a "Warm up sccache server" step after each `Setup sccache` retries `sccache --show-stats` with backoff, so a startup blip is retried instead of killing a ~25-min job, and a genuinely-down backend fails fast in ~1 min. Validated in run `28028377975`: macOS x86_64 went green (31 min) and no job hit the startup flake. (Run `28028377975` is "failure" overall only because of the two pre-existing reds — Fedora Rawhide + ubuntu-24.04-coverage — which also fail on `master`.)

‡ Not sccache-wrapped (Alpine `docker`-isolated; Android/manylinux already <5 min) — deltas are runner/layer-cache variance, not cache effect. Alpine's 16→9 is noise, not attributable to W3.
