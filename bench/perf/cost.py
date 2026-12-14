#!/usr/bin/env python3
"""Cost per request of two builds, run in turn: user instructions and cycles, kernel cycles, throughput and allocations.
cost.py <before work folder> <after work folder> [--cells plain-64,json-64] [--reps 5]; the folders are run.py's."""
import argparse, json, re, statistics, subprocess, sys, time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(1, str(Path(__file__).resolve().parent.parent))
import importlib.util
spec = importlib.util.spec_from_file_location("perf_run", Path(__file__).resolve().parent / "run.py")
perf_run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(perf_run)

SECONDS = 8


def once(work, cell):
    mode, size, conns = perf_run.parse(cell)
    ctx = argparse.Namespace(work=work)
    port = perf_run.free_port()
    server = perf_run.Server(perf_run.command(ctx, "epoll", mode, port), port)
    try:
        load = subprocess.Popen(perf_run.load_command(ctx, mode, port, conns, size, warmup=1, duration=SECONDS + 2), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        load.stderr.readline()
        time.sleep(1.5)
        perf = subprocess.run(["perf", "stat", "-x,", "-e", "instructions:u,cycles:u,cycles:k", "-p", str(server.process.pid), "--", "sleep", str(SECONDS)], capture_output=True, text=True, timeout=60)
        out = json.loads(load.communicate(timeout=60)[0])
    finally: server.stop()
    counts = {f[2]: int(f[0]) for f in (line.split(",") for line in perf.stderr.splitlines()) if len(f) > 3 and f[0].isdigit()}
    requests = out["rps"] * SECONDS
    return {"instructions:u": counts["instructions:u"] / requests, "cycles:u": counts["cycles:u"] / requests, "cycles:k": counts["cycles:k"] / requests, "req/s": out["rps"]}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--cells", default="plain-64,json-64")
    parser.add_argument("--reps", type=int, default=5)
    parser.add_argument("--raw", type=Path, help="write every run as JSON")
    args = parser.parse_args()
    builds, runs = {"before": args.before.resolve(), "after": args.after.resolve()}, {}
    for cell in args.cells.split(","):
        for rep in range(args.reps):
            for name in ("before", "after") if rep % 2 == 0 else ("after", "before"):
                runs.setdefault(f"{cell}|{name}", []).append(once(builds[name], cell))
        allocations = {}
        for name, work in builds.items():
            mode, _, conns = perf_run.parse(cell)
            allocations[name] = perf_run.traced(argparse.Namespace(work=work), mode, conns, 0, work / "trace.log")["allocs_per_req"]
        print(f"\n{cell}: allocations per request {allocations['before']:.2f} -> {allocations['after']:.2f}")
        for key in ("instructions:u", "cycles:u", "cycles:k", "req/s"):
            before, after = ([r[key] for r in runs[f"{cell}|{name}"]] for name in ("before", "after"))
            change = 100 * (statistics.median(after) - statistics.median(before)) / statistics.median(before)
            print(f"  {key:15} {perf_run.spread(before)} -> {perf_run.spread(after)}  {change:+.1f}%")
    if args.raw: args.raw.write_text(json.dumps(runs, indent=1))


if __name__ == "__main__": main()
