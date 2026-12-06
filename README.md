# BuildFlow

BuildFlow takes a CMake compilation database and a linker command, compiles independent C or C++ files in parallel, and links the executable. It can reuse verified GCC objects on repeat builds or run compiles in separate worker processes and recover when one dies.

## Build and run the recovery demo

Use Linux or Ubuntu in WSL2. You need a C++20 compiler, CMake 3.20 or later, a build tool, OpenSSL development headers and GoogleTest for the test build. From the BuildFlow checkout on Ubuntu:

```bash
sudo apt install build-essential cmake libssl-dev libgtest-dev git python3
build_dir=$(mktemp -d "$HOME/buildflow-build.XXXXXX")
cmake -S . -B "$build_dir" -DCMAKE_BUILD_TYPE=Release
cmake --build "$build_dir" --parallel 4
ctest --test-dir "$build_dir" --output-on-failure
bash examples/worker_recovery.sh "$build_dir/buildflow"
```

The demo starts two worker processes and holds the first one in a compile. It kills that worker, shows the same task assigned to the survivor with a new attempt ID, and runs the linked program. The demo uses a temporary build directory.

## Build an existing target

Configure the target with CMake's Unix Makefiles generator and `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`. Create its output directories and any required generated inputs. Pass the target's compilation database and linker arguments, with the linker working directory set to the directory CMake uses. For a small project with one target, the command looks like this:

```bash
"$build_dir/buildflow" -j 4 --link-dir /path/to/target-build \
    /path/to/target-build/compile_commands.json -- \
    /usr/bin/g++ CMakeFiles/app.dir/main.cpp.o -o app
```

- **Local build.** `-j 4` runs up to four compile jobs. The default queue is FIFO. Capture a baseline with `--print-profile > timings.txt` and use `--schedule critical-path --profile timings.txt` to prioritize jobs using their measured durations.
- **Object cache.** Add `--cache-dir /path/to/cache --explain` to see why each object was restored or compiled. On Ubuntu, start the command with `env -i HOME="$HOME" PATH=/usr/bin:/bin LC_ALL=C` for the same compiler environment used in the cache benchmark.
- **Worker processes.** Replace `-j 4` with `--workers 4`. Worker mode uses FIFO and sends eligible GCC compiles to processes on the same machine over loopback TCP. Other compiles and linking run on the coordinator.

## Architecture

```mermaid
flowchart LR
    DB["compile_commands.json and linker arguments"] --> Graph["Compile tasks and link dependencies"]
    Graph --> Local["Local scheduler"]
    Graph --> Coordinator["TCP coordinator"]
    Local --> Cache["Optional GCC object cache"]
    Cache --> Executor["Local compiler processes"]
    Cache --> Objects["Ready object files"]
    Executor --> Objects
    Coordinator <-->|"Pull, heartbeat, result"| Workers["Worker processes"]
    Coordinator -->|"Publish current attempt"| Objects
    Objects --> Link["Link executable"]
```

The local scheduler releases the link step once all its object dependencies are available. GCC generates dependency files so the build sees the headers the compiler actually reads. Cache hits use a verified fingerprint of the command, environment, GCC toolchain and compiler inputs. A cache bypass runs the original compile.

Workers write to private staging paths and send object bytes to the coordinator. A disconnect or missed heartbeats returns an unfinished compile to the queue. The coordinator publishes the result only when its connection and attempt ID still match the active assignment. [Design decisions](docs/DECISIONS.md) · [Worker protocol](docs/PROTOCOL.md)

## Benchmarks

Fastfetch 2.72.0, 242 C object files, Ubuntu WSL2 on one PC. Each cell is the median wall time of three builds. The runner checks the executable after each timed build.

**Tuned local build at four jobs.** With an existing timing profile, BuildFlow's critical-path scheduler finished in **17.888 s** versus **25.933 s** for `make -j4`, a **31.0% reduction in median clean-build time**. BuildFlow finished first in all three matched pairs. The separate FIFO build used to collect the profile took 25.543 s. [Samples and reproduction steps](bench/README.md#critical-path-buildflow-versus-make)

The TCP worker and object-cache experiments used the following configurations.

| Concurrent jobs | GNU Make, clean | BuildFlow TCP workers, clean | BuildFlow local, empty cache | BuildFlow local, populated cache |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 69.362 s | 82.085 s | 91.309 s | 17.064 s |
| 2 | 37.319 s | 41.740 s | 46.240 s | 7.225 s |
| 4 | 26.732 s | 25.454 s | 29.246 s | 4.144 s |

GNU Make had the lower median at one and two jobs. The two sets of four-job clean samples overlapped. Every populated-cache run restored 233 objects and compiled the remaining nine. The worker measurements use loopback TCP on the same host. [Reproduction commands, raw samples and machine details](bench/README.md#stage-4-worker-and-cache-measurements)

## Limitations

- The CLI expects a compilation database for one executable and a separate linker command. Use the project's normal build tooling to prepare generated inputs.
- Cache reuse covers a reviewed subset of GCC commands and Linux toolchains. Unsupported inputs and toolchains use ordinary compilation. The cache still runs input checks on repeat builds, and the linker runs each time.
- Worker mode assumes a trusted Linux host with a shared input tree and toolchain. It uses a single coordinator and has no authentication, encryption or worker sandbox. If the coordinator fails, restart the build. Caching and profiling are available in local mode.
