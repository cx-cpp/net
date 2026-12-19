#!/usr/bin/env python3
"""The same HTTP server built with epoll and with io_uring (IEUM_NET_IOURING), on one core, with wrk on the others.

usage: iouring.py <work dir>   builds both libraries under the work dir. Needs wrk, cmake and Linux 5.19 or newer.
"""
import datetime, json, os, platform, re, socket, statistics, subprocess, sys, time
from pathlib import Path

BENCH = Path(__file__).resolve().parent
NET = BENCH.parent
REPO = NET.parent.parent
WORK = Path(sys.argv[1]).resolve()
BUILDS = {"epoll": "OFF", "io_uring": "ON"}
# name, path, connections, pipelined requests per write
CASES = [("13 B, 1 connection", "/", 1, 1), ("13 B, 16 connections", "/", 16, 1), ("13 B, 128 connections", "/", 128, 1),
         ("13 B, 512 connections", "/", 512, 1), ("13 B, 2000 connections", "/", 2000, 1), ("13 B, 128 connections, pipeline 16", "/", 128, 16),
         ("2 KiB, 64 connections", "/2k", 64, 1), ("2 KiB, 512 connections", "/2k", 512, 1), ("64 KiB, 64 connections", "/64k", 64, 1)]
WARMUP, SECONDS, ROUNDS = 2, 8, 3
CPUS = os.cpu_count()


def build(name):
    out = WORK / name
    subprocess.run(["cmake", "-S", str(REPO), "-B", str(out), "-DCMAKE_BUILD_TYPE=Release", "-DIEUM_BUILD_TESTS=OFF", "-DIEUM_BUILD_EXAMPLES=OFF",
                    f"-DIEUM_NET_IOURING={BUILDS[name]}"], check=True, capture_output=True)
    subprocess.run(["cmake", "--build", str(out), "-j", "--target", "ieum_net"], check=True, capture_output=True)
    server = out / "iouring_server"
    subprocess.run(["g++", "-std=c++20", "-O3", "-DNDEBUG", f"-I{NET / 'include'}", f"-I{REPO / 'include'}", str(BENCH / "iouring/server.cpp"),
                    str(out / "libs/net/libieum_net.a"), "-pthread", "-o", str(server)], check=True)
    return server


def cpu_seconds(pid):
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def wrk(url, connections, depth, seconds):
    script = WORK / "report.lua"
    script.write_text(f"""init = function() local r = {{}} for i = 1, {depth} do r[i] = wrk.format() end all = table.concat(r) end
request = function() return all end
done = function(s, l) local e = s.errors io.write(string.format('RESULT %d %d %d %d %d\\n', s.requests, s.duration, l:percentile(50), l:percentile(99),
    e.connect + e.read + e.write + e.status + e.timeout)) end
""")
    threads = min(CPUS - 1, connections, 4)
    out = subprocess.run(["taskset", "-c", f"1-{CPUS - 1}", "wrk", f"-t{threads}", f"-c{connections}", f"-d{seconds}s", "-s", str(script), url],
                         check=True, capture_output=True, text=True).stdout
    return [int(v) for v in re.search(r"^RESULT (\d+) (\d+) (\d+) (\d+) (\d+)", out, re.M).groups()]


def measure(server_binary, name, case):
    label, path, connections, depth = case
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    server = subprocess.Popen(["taskset", "-c", "0", str(server_binary), str(port)], stdout=subprocess.PIPE, text=True)
    try:
        if server.stdout.readline().strip() != name: raise RuntimeError(f"the {name} build does not use {name}")
        url = f"http://127.0.0.1:{port}{path}"
        wrk(url, connections, depth, WARMUP)
        before = cpu_seconds(server.pid)
        requests, microseconds, p50, p99, errors = wrk(url, connections, depth, SECONDS)
        cpu = cpu_seconds(server.pid) - before
        if server.poll() is not None: raise RuntimeError("the server exited")
        return {"build": name, "case": label, "requests_per_s": requests / (microseconds / 1e6), "cpu_us_per_request": cpu / requests * 1e6,
                "server_cpu_pct": 100 * cpu / (microseconds / 1e6), "p50_us": p50, "p99_us": p99, "errors": errors}
    finally:
        server.kill()
        server.wait()


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    servers = {name: build(name) for name in BUILDS}
    runs = []
    for _ in range(ROUNDS):
        for case in CASES:
            for name in BUILDS:
                runs.append(measure(servers[name], name, case))
                print(json.dumps(runs[-1]), flush=True)
    result = {"date": datetime.date.today().isoformat(), "kernel": platform.release(), "cpus": CPUS,
              "compiler": subprocess.run(["g++", "--version"], capture_output=True, text=True).stdout.splitlines()[0],
              "commit": subprocess.run(["git", "-C", str(NET), "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip(),
              "seconds": SECONDS, "rounds": ROUNDS, "runs": runs}
    out = NET / "docs/benchmarks/raw" / f"iouring-{datetime.datetime.now():%Y%m%d-%H%M%S}.json"
    out.write_text(json.dumps(result, indent=1) + "\n")
    print(f"\n{'case':38} " + " ".join(f"{n + ' req/s':>16} {'cpu us':>7} {'p99 us':>7}" for n in BUILDS))
    for label, *_ in CASES:
        cells = []
        for name in BUILDS:
            these = [r for r in runs if r["case"] == label and r["build"] == name]
            median = lambda key: statistics.median(r[key] for r in these)
            cells.append(f"{median('requests_per_s'):16.0f} {median('cpu_us_per_request'):7.2f} {median('p99_us'):7.0f}")
        print(f"{label:38} " + " ".join(cells))
    print(f"errors: {sum(r['errors'] for r in runs)}\n{out}")


main()
