#!/usr/bin/env python3
"""Compare build tools, BuildFlow schedulers or BuildFlow cache states on one CMake executable."""

import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import tempfile
import time


def capture(command, *, env=None):
    return subprocess.check_output(command, text=True, env=env).strip()


def run(command, log, env, *, timed=False, cwd=None, stdout=None):
    with log.open("wb") as output:
        start = time.perf_counter() if timed else None
        status = subprocess.run(command, stdout=stdout or output, stderr=output, env=env, cwd=cwd)
        elapsed = time.perf_counter() - start if timed else None
        if status.returncode:
            output.flush()
            with log.open("rb") as error_log:
                error_log.seek(max(0, output.tell() - 8192))
                tail = error_log.read().decode(errors="replace")
            raise ValueError(f"exit {status.returncode} from {shlex.join(map(str, command))}\n{tail}")
        return elapsed


def file_output(arguments, directory):
    outputs = []
    tokens = iter(arguments[1:])
    for argument in tokens:
        if argument == "-o":
            outputs.append(next(tokens, ""))
        elif argument.startswith("-o"):
            outputs.append(argument[2:])
    if len(outputs) != 1 or outputs[0] in ("", "-"):
        raise ValueError("expected exactly one file output in the compiler or linker command")
    return (directory / outputs[0]).resolve()


def inspect_target(build, target):
    database = build / "compile_commands.json"
    commands = database.read_bytes()
    entries = json.loads(commands)
    links = list(build.glob(f"**/CMakeFiles/{target}.dir/link.txt"))
    if len(links) != 1:
        raise ValueError(f"expected one CMake Makefile link.txt for {target}, found {len(links)}")
    link_file = links[0]
    lines = [line for line in link_file.read_text().splitlines() if line.strip()]
    if len(lines) != 1:
        raise ValueError("the target needs one direct linker command")
    link = shlex.split(lines[0])
    if not link or any(arg.startswith("@") or arg in ("&&", ";", "|", ">", "<") for arg in link):
        raise ValueError("the link command must use literal arguments and object paths")

    link_directory = link_file.parents[2]
    executable = file_output(link, link_directory)
    objects = set()
    compilers = set()
    for entry in entries:
        argv = entry["arguments"] if "arguments" in entry else shlex.split(entry["command"])
        directory = Path(entry["directory"])
        if not argv or "-c" not in argv or any(arg.startswith("@") for arg in argv):
            raise ValueError("expected direct compilation commands with explicit inputs")
        compiler = shutil.which(argv[0]) if "/" not in argv[0] else directory / argv[0]
        if compiler is None or not os.access(compiler, os.X_OK):
            raise ValueError(f"compiler is unavailable: {argv[0]}")
        if Path(compiler).resolve().name in {"ccache", "sccache", "distcc", "icecc"}:
            raise ValueError("use a direct compiler without a cache or distributed launcher")
        compilers.add(str(compiler))
        output = file_output(argv, directory)
        if output in objects:
            raise ValueError(f"duplicate object in compilation database: {output}")
        objects.add(output)

    link_objects = {(link_directory / arg).resolve() for arg in link if arg.endswith((".o", ".obj"))}
    if not objects or objects != link_objects:
        raise ValueError("use a configuration whose compilation database contains exactly the objects linked by the target")
    for path in objects | {executable}:
        if not path.is_relative_to(build) or path.exists() or path.is_symlink():
            raise ValueError(f"expected a fresh output inside the build directory: {path}")
        path.parent.mkdir(parents=True, exist_ok=True)
    return commands, lines[0], link_directory, link, executable, objects, compilers


def check_revision(source, commit):
    if not re.fullmatch(r"[0-9a-fA-F]{40}|[0-9a-fA-F]{64}", commit):
        raise ValueError("--commit requires the full commit ID")
    git = ["git", "-C", source]
    if capture([*git, "rev-parse", "HEAD"]) != commit.lower():
        raise ValueError("source HEAD does not match --commit")
    if capture([*git, "status", "--porcelain", "--untracked-files=normal"]):
        raise ValueError("the source checkout has local changes")


def report_environment(source, work, compilers, env):
    if "microsoft" in os.uname().release.lower():
        print("Benchmark environment: WSL on Windows")
    print(capture(["uname", "-srmo"], env=env))
    cpu = capture(["lscpu"], env=env).splitlines()
    for line in cpu:
        if line.partition(":")[0] in {"Model name", "CPU(s)", "Core(s) per socket", "Socket(s)"}:
            print(line)
    print(Path("/proc/meminfo").read_text().splitlines()[0])
    for label, directory in (("Source", source), ("Build", work)):
        print(f"{label} filesystem", capture(["findmnt", "-n", "-o", "SOURCE,FSTYPE", "-T", directory]))
    print(capture(["lsblk", "-o", "NAME,TYPE,ROTA,MODEL"]))
    for program in ("cmake", "make", *sorted(compilers)):
        print(capture([program, "--version"], env=env).splitlines()[0])


def compare(args):
    source = args.source.resolve()
    buildflow = args.buildflow.resolve()
    checkout = Path(capture(["git", "-C", source, "rev-parse", "--show-toplevel"])).resolve()
    work_parent = args.work_dir.resolve() if args.work_dir else checkout.parent
    if not (source / "CMakeLists.txt").is_file():
        raise ValueError("--source must contain CMakeLists.txt")
    if not buildflow.is_file() or not os.access(buildflow, os.X_OK):
        raise ValueError("--buildflow must point to an executable")
    if work_parent.is_relative_to(checkout):
        raise ValueError("place --work-dir outside the source checkout")
    check_revision(source, args.commit)
    jobs = args.jobs or [1, 2, 4]
    env = {**os.environ, "LC_ALL": "C", "CCACHE_DISABLE": "1"}
    for name in ("MAKEFLAGS", "MFLAGS", "GNUMAKEFLAGS", "MAKEFILES"):
        env.pop(name, None)

    with tempfile.TemporaryDirectory(prefix="buildflow-bench-", dir=work_parent) as scratch:
        work = Path(scratch).resolve()
        build = work / "build"
        log = work / "output.log"
        profile = work / "durations.txt"
        expected = None

        def build_once(tool, count, *, timed=False, cache=None):
            nonlocal expected
            if tool != "warm" and build.exists():
                shutil.rmtree(build)
            if tool != "warm":
                run(["cmake", "-S", source, "-B", build, *args.cmake_arg, "-G", "Unix Makefiles",
                     "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                     "-DCMAKE_UNITY_BUILD=OFF", "-DCMAKE_C_COMPILER_LAUNCHER=",
                     "-DCMAKE_CXX_COMPILER_LAUNCHER="], log, env)
            database, line, link_dir, link, executable, objects, compilers = inspect_target(build, args.target)
            if expected is None:
                expected = (database, line)
                print(f"Commit {args.commit} · target {args.target} · {len(objects)} objects", flush=True)
                if not args.verify_only:
                    print("Extra CMake options", shlex.join(args.cmake_arg) or "(none)")
                    report_environment(source, work, compilers, env)
            if expected != (database, line):
                raise ValueError("CMake emitted different compile or link commands between runs")
            if tool == "Make":
                command = ["make", "-C", build, f"-j{count}", args.target]
            else:
                options = ["--workers" if tool == "TCP workers" else "-j", str(count)]
                if tool == "profile":
                    options += ["--print-profile"]
                elif tool == "critical-path":
                    options += ["--schedule", "critical-path", "--profile", profile]
                elif tool == "fifo":
                    options += ["--schedule", "fifo"]
                elif cache is not None:
                    options += ["--cache-dir", cache, "--explain"]
                command = [buildflow, *options, "--link-dir", link_dir,
                           build / "compile_commands.json", "--", *link]
            if tool == "profile":
                with profile.open("xb") as output:
                    elapsed = run(command, log, env, timed=timed, stdout=output)
            else:
                elapsed = run(command, log, env, timed=timed)
            if not all(path.is_file() for path in objects) or not executable.is_file():
                raise ValueError(f"{tool} did not produce the expected objects and executable")
            if tool == "TCP workers":
                lines = log.read_text(errors="replace").splitlines()
                assignments = [line for line in lines if re.fullmatch(
                    r"Worker \d+ assigned task \d+ attempt \d+", line)]
                task_ids = {line.split()[4] for line in assignments}
                if (not task_ids or len(task_ids) != len(assignments) or
                        any(line.startswith("Lost worker ") for line in lines)):
                    raise ValueError("expected TCP worker assignments without retries in the timing trial")
                print(f"TCP workers N={count}: {len(task_ids)}/{len(objects)} compiles assigned over TCP",
                      flush=True)
            if cache is not None:
                lines = log.read_text(errors="replace").splitlines()
                hits = sum(line.startswith("Reused ") for line in lines)
                compiled = sum(line.startswith("Compiled ") for line in lines)
                if hits + compiled != len(objects) or (tool == "cold" and hits):
                    raise ValueError("unexpected accounting in cache trial")
                print(f"{tool} -j{count}: {hits} reused, {compiled} compiled", flush=True)
                reasons = Counter(line.split('": ', 1)[1] for line in lines if line.startswith('"') and '": ' in line)
                for reason, total in reasons.most_common(4):
                    print(f"  {total} {reason}", flush=True)
            run([executable, *args.verify_arg], log, env, cwd=link_dir)
            if tool == "cold":
                for path in objects | {executable}:
                    path.unlink()
            return elapsed

        if args.compare_cache:
            for count in jobs:
                samples = {"cold": [], "warm": []}
                for trial in range(1 if args.verify_only else args.runs):
                    with tempfile.TemporaryDirectory(dir=work) as cache:
                        for tool in samples:
                            samples[tool].append(build_once(tool, count, timed=not args.verify_only, cache=cache))
                if not args.verify_only:
                    for tool, times in samples.items():
                        print(f"{tool} -j{count} median {statistics.median(times):.3f} s; samples " +
                              ", ".join(f"{t:.3f}" for t in times), flush=True)
            return

        tools = ("BuildFlow", "Make")
        if args.compare_schedulers:
            tools = ("fifo", "critical-path")
        elif args.compare_workers:
            tools = ("TCP workers", "Make")
        elif args.compare_critical_path_make:
            tools = ("critical-path", "Make")
        if args.compare_schedulers or args.compare_critical_path_make:
            count = 1 if args.compare_schedulers else max(jobs)
            seconds = build_once("profile", count, timed=not args.verify_only)
            if seconds is not None:
                print(f"Separate profiling build at -j{count}: {seconds:.3f} s (excluded from trials)", flush=True)
        for tool in tools:
            build_once(tool, jobs[0])
            print(f"{tool} verified with concurrency {jobs[0]}", flush=True)
        if args.verify_only:
            return
        print("Clean object state. Filesystem caches kept between runs after the untimed warmup.")
        print("jobs\ttool\tmedian_s\tmin_s\tmax_s\tsamples_s", flush=True)
        for count in jobs:
            samples = {tool: [] for tool in tools}
            for trial in range(args.runs):
                order = tools if trial % 2 == 0 else reversed(tools)
                for tool in order:
                    elapsed = build_once(tool, count, timed=True)
                    samples[tool].append(elapsed)
                    if args.compare_schedulers or args.compare_critical_path_make:
                        print(f"Trial {trial + 1} at -j{count}: {tool} {elapsed:.3f} s", flush=True)
            for tool, values in samples.items():
                raw = ", ".join(f"{value:.3f}" for value in values)
                print(f"{count}\t{tool}\t{statistics.median(values):.3f}\t"
                      f"{min(values):.3f}\t{max(values):.3f}\t{raw}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "buildflow"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--work-dir", type=Path)
    parser.add_argument("--jobs", action="append", type=int, help="repeatable, defaults to 1, 2, and 4")
    parser.add_argument("--runs", type=int, default=3, help="timed runs per tool and job count")
    parser.add_argument("--cmake-arg", action="append", default=[], help="repeatable, use --cmake-arg=-DNAME=VALUE")
    parser.add_argument("--verify-arg", action="append", default=[], help="repeatable argument for the built executable")
    parser.add_argument("--verify-only", action="store_true", help="build and run both outputs without timing")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--compare-cache", action="store_true", help="time paired empty-cache and populated-cache builds")
    modes.add_argument("--compare-schedulers", action="store_true",
                        help="compare FIFO and critical-path using a separate serial timing profile")
    modes.add_argument("--compare-workers", action="store_true",
                        help="compare loopback TCP workers with GNU Make at equal concurrency")
    modes.add_argument("--compare-critical-path-make", action="store_true",
                        help="compare profiled local BuildFlow with GNU Make")
    parser.add_argument("--allow-wsl", action="store_true", help="enable timed runs under WSL on Windows")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_][a-zA-Z0-9_.+-]*", args.target):
        parser.error("--target must be a CMake executable target name")
    if any(job < 1 for job in (args.jobs or [])) or args.runs < 3:
        parser.error("job counts must be positive and --runs must be at least 3")
    if args.compare_workers and any(job > 64 for job in (args.jobs or [])):
        parser.error("TCP worker counts must be at most 64")
    if any(not re.match(r"^-D[A-Za-z_][A-Za-z_0-9]*(?::[A-Za-z_]+)?=", option)
           for option in args.cmake_arg):
        parser.error("--cmake-arg accepts CMake cache definitions in -DNAME=VALUE form")
    if sys.platform != "linux":
        parser.error("the build runner requires Linux")
    if not args.verify_only and not args.allow_wsl and "microsoft" in os.uname().release.lower():
        parser.error("use --allow-wsl for a labeled WSL comparison or --verify-only for an untimed build")
    try:
        compare(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"benchmark: {error}\n")


if __name__ == "__main__":
    main()
