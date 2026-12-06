# BuildFlow benchmarks

The Stage 1 benchmark builds Fastfetch 2.72.0 at commit `27b8f8bb21f19241b7b68f79af49f35ad61f4edc`. In the WSL2 verification, its Release configuration contained 242 C compile jobs and one executable. Both BuildFlow and GNU Make produced an executable that ran `fastfetch --version` successfully at `-j4`. [Fastfetch release](https://github.com/fastfetch-cli/fastfetch/releases/tag/2.72.0)

## Setup

Run the following from the BuildFlow checkout on Linux with Bash, Git, Python 3.9 or newer, CMake, GNU Make, GCC, and `lscpu`, `findmnt`, and `lsblk`. Building the current BuildFlow also requires the OpenSSL development package (`libssl-dev` on Ubuntu). The commands create fresh source and build directories in your Linux home directory.

```bash
set -e -o pipefail
benchmark_dir=$(mktemp -d "$HOME/buildflow-benchmark.XXXXXX")
git clone --depth 1 --branch 2.72.0 https://github.com/fastfetch-cli/fastfetch.git \
    "$benchmark_dir/fastfetch"

cmake -S . -B "$benchmark_dir/buildflow" \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$benchmark_dir/buildflow" --parallel 4
```

## Stage 1 local build comparison

```bash

python3 bench/compare.py \
    --source "$benchmark_dir/fastfetch" \
    --commit 27b8f8bb21f19241b7b68f79af49f35ad61f4edc \
    --target fastfetch --buildflow "$benchmark_dir/buildflow/buildflow" \
    --cmake-arg=-DBUILD_FLASHFETCH=OFF --cmake-arg=-DBUILD_TESTS=OFF \
    --cmake-arg=-DENABLE_LTO=OFF --jobs 4 --jobs 2 --jobs 1 --runs 3 \
    --verify-arg=--version --allow-wsl \
    | tee "$benchmark_dir/results.txt"
```

The configuration disables Fastfetch's alternate executable, tests, and link-time optimization. For an untimed WSL check, use `--jobs 4 --verify-only` in place of the timed options.

Each trial starts with a fresh Release build tree at the same path. The runner checks that CMake produces identical compile and link commands across trials and that the database lists exactly the objects passed to the linker. It configures the tree before timing and checks the produced objects and runs the executable afterward.

The recorded interval is wall time from launching each build tool through its exit. It includes that tool's command loading, dependency handling, compilation, and linking. The comparison covers both complete local build paths, including Make's generated build rules and BuildFlow's header scan. An untimed pair warms up the filesystem. Filesystem caches are kept between trials, and the runner alternates which tool goes first.

## Recorded WSL2 results

| Jobs | BuildFlow median | GNU Make median |
| ---: | ---: | ---: |
| 1 | 107.454 s | 110.685 s |
| 2 | 53.421 s | 60.346 s |
| 4 | 40.658 s | 44.163 s |

Each median uses three samples on the same PC. Timings varied between runs, especially at two jobs, where one BuildFlow run took 87.998 s. [Raw samples and environment](results/fastfetch-2.72.0-wsl2.txt)

## FIFO and critical-path experiment

After the checkout and Release build above, run the following in the same shell.

```bash
python3 bench/compare.py \
    --source "$benchmark_dir/fastfetch" \
    --commit 27b8f8bb21f19241b7b68f79af49f35ad61f4edc \
    --target fastfetch --buildflow "$benchmark_dir/buildflow/buildflow" \
    --cmake-arg=-DBUILD_FLASHFETCH=OFF --cmake-arg=-DBUILD_TESTS=OFF \
    --cmake-arg=-DENABLE_LTO=OFF --jobs 4 --jobs 2 --runs 3 \
    --verify-arg=--version --allow-wsl --compare-schedulers \
    | tee "$benchmark_dir/scheduler-results.txt"
```

The runner first builds once with FIFO at one job and collects elapsed time per task. It reuses that profile for every critical-path trial. Each policy gets one untimed warm-up. The timed pairs use the same BuildFlow binary, clean outputs, warm filesystem, compiler commands and job limit. Profile collection is reported separately. Reading the profile and computing priorities are part of the timed critical-path builds. The runner checks the objects and executes `fastfetch --version` after every build.

| Jobs | FIFO median | Critical-path median | Reduction in median build time |
| ---: | ---: | ---: | ---: |
| 2 | 35.332 s | 30.141 s | 14.7% |
| 4 | 27.011 s | 18.944 s | 29.9% |

Priority finished sooner in all six matched pairs on this WSL2 PC. The separate profiling build took 76.250 s. Use the FIFO values in this table for the scheduling comparison because both policies ran in the same session. [Raw samples, run order and environment](results/fastfetch-2.72.0-wsl2-schedulers.txt)

## Stage 2 object cache

With the pinned checkout and Release executable from above, run three pairs in the Ubuntu filesystem.

```bash
env -i HOME="$HOME" PATH=/usr/bin:/bin LC_ALL=C python3 bench/compare.py \
    --source "$benchmark_dir/fastfetch" --target fastfetch \
    --commit 27b8f8bb21f19241b7b68f79af49f35ad61f4edc \
    --buildflow "$benchmark_dir/buildflow/buildflow" \
    --cmake-arg=-DBUILD_FLASHFETCH=OFF --cmake-arg=-DBUILD_TESTS=OFF \
    --cmake-arg=-DENABLE_LTO=OFF --verify-arg=--version \
    --jobs 4 --runs 3 --allow-wsl --compare-cache
```

Each pair starts with an empty BuildFlow cache and clean object paths. After checking the cold executable the runner removes its objects and binary. The warm build uses the same configured tree and populated cache. Both timed intervals include probing, compiling or restoring, and linking. Configuration, cleanup and the executable check are outside the interval. Filesystem caches are retained throughout.

| Fastfetch on WSL2, four jobs | Median | Objects restored | Objects compiled |
| --- | ---: | ---: | ---: |
| Empty object cache | 29.331 s | 0 | 242 |
| Populated object cache | 4.311 s | 233 | 9 |

Across all three pairs, seven jobs bypassed reuse for unsupported pragmas, one failed the strict preprocessor probe and one produced compiler diagnostics. Each build produced an executable that ran `fastfetch --version`. [Raw samples and machine details](results/fastfetch-2.72.0-wsl2-cache.txt)

## Stage 4 worker and cache measurements

Use the pinned Fastfetch checkout and Release BuildFlow executable from [setup](#setup). Run the two comparisons sequentially in the Ubuntu filesystem.

```bash
benchmark_args=(
    --source "$benchmark_dir/fastfetch" --work-dir "$benchmark_dir"
    --commit 27b8f8bb21f19241b7b68f79af49f35ad61f4edc
    --target fastfetch --buildflow "$benchmark_dir/buildflow/buildflow"
    --cmake-arg=-DBUILD_FLASHFETCH=OFF --cmake-arg=-DBUILD_TESTS=OFF
    --cmake-arg=-DENABLE_LTO=OFF --verify-arg=--version
    --jobs 4 --jobs 2 --jobs 1 --runs 3 --allow-wsl
)
env -i HOME="$HOME" PATH=/usr/bin:/bin LC_ALL=C python3 bench/compare.py \
    "${benchmark_args[@]}" --compare-workers | tee "$benchmark_dir/worker-results.txt"
env -i HOME="$HOME" PATH=/usr/bin:/bin LC_ALL=C python3 bench/compare.py \
    "${benchmark_args[@]}" --compare-cache | tee "$benchmark_dir/cache-results.txt"
```

The worker comparison starts with an untimed pair at four jobs. Every timed trial starts with clean object paths. It pairs BuildFlow's loopback TCP workers with GNU Make using the same concurrency, alternates which tool runs first, and reports how many compiles ran over TCP. In the separate cache comparison, the local BuildFlow scheduler runs one empty-cache build followed by one populated-cache build per pair. Object files and the executable are removed before the populated-cache build, so the measured reuse comes from the cache store. Configuration and executable checks are outside the timed interval. Both comparisons retain operating system filesystem caches.

The recorded Stage 4 runs used BuildFlow's Stage 3 implementation at `44fbe77` in Release mode. Ubuntu WSL2 reported an Intel Core i5-12450H, 12 logical CPUs and 7,951,120 KiB of memory. Source and build directories were on WSL2's ext4 virtual disk. All 242 compiles ran over TCP in every worker trial. Every populated-cache trial restored 233 objects. The logs contain each elapsed time, the three-run medians, and the toolchain versions. [Worker and Make samples](results/fastfetch-2.72.0-wsl2-stage4-workers.txt) · [Cache samples](results/fastfetch-2.72.0-wsl2-stage4-cache.txt)

## Critical-path BuildFlow versus Make

Use the pinned checkout and Release executable from [setup](#setup).

```bash
env -i HOME="$HOME" PATH=/usr/bin:/bin LC_ALL=C python3 bench/compare.py \
    --source "$benchmark_dir/fastfetch" --work-dir "$benchmark_dir" \
    --commit 27b8f8bb21f19241b7b68f79af49f35ad61f4edc \
    --target fastfetch --buildflow "$benchmark_dir/buildflow/buildflow" \
    --cmake-arg=-DBUILD_FLASHFETCH=OFF --cmake-arg=-DBUILD_TESTS=OFF \
    --cmake-arg=-DENABLE_LTO=OFF --verify-arg=--version \
    --jobs 4 --runs 3 --allow-wsl --compare-critical-path-make \
    | tee "$benchmark_dir/critical-path-vs-make.txt"
```

The runner collects one timing profile from a clean local FIFO build at four jobs. Both tools then get an untimed warm-up. Each timed build starts with fresh object paths and uses four compile slots. BuildFlow reads the same profile in all three trials and compiles all objects. The filesystem stays warm, and the runner alternates tool order across pairs. Profile collection is reported separately, so the timed comparison describes builds with an existing profile.

| Tool at four jobs | Trial 1 | Trial 2 | Trial 3 | Median |
| --- | ---: | ---: | ---: | ---: |
| BuildFlow critical-path | 17.888 s | 18.285 s | 17.531 s | 17.888 s |
| GNU Make | 26.622 s | 24.269 s | 25.933 s | 25.933 s |

The profiled scheduler reduced the median by 31.0% in this run. The one-time profile collection build took 25.543 s. The measurement used the local scheduler at commit `3733e20` in Release mode on the WSL2 PC described above. [Raw samples and environment](results/fastfetch-2.72.0-wsl2-critical-path-vs-make.txt)
