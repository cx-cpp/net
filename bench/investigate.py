#!/usr/bin/env python3
"""Why is one server faster than another? Per-request CPU split, libc call counts and a sampled profile of single-threaded HTTP servers."""
import argparse, collections, json, os, re, signal, statistics, subprocess, time
from pathlib import Path
from run import BENCH, free_port, sh, stop, cpu_seconds

ROOT = BENCH.parent
SERVER_CPU, LOAD_CPUS = "0", "1-4"
SERVERS = {"itda": "cpp/itda_http", "Boost.Beast": "cpp/beast_http", "Beast without the per-request timeout": "cpp/beast_http_notimer", "Asio with hand-written HTTP": "cpp/asio_http_raw", "Drogon": "cpp/drogon_http"}


def start(binary, env=None):
    import socket
    port = free_port()
    server = subprocess.Popen(["taskset", "-c", SERVER_CPU, str(binary), str(port)], env=dict(os.environ, GOMAXPROCS="1", **(env or {})), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=1).close()
            return server, port
        except OSError: time.sleep(0.05)
    stop(server)
    raise RuntimeError(f"{binary} did not start")


def wrk(port, conns, seconds):
    text = sh("taskset", "-c", LOAD_CPUS, "wrk", "-t4", f"-c{conns}", f"-d{seconds}s", f"http://127.0.0.1:{port}/")
    return int(re.search(r"(\d+) requests in", text)[1])


def cpu_split(pid):
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    tick = os.sysconf("SC_CLK_TCK")
    return int(fields[11]) / tick, int(fields[12]) / tick


def clean_run(binary, conns, warmup, seconds):
    server, port = start(binary)
    try:
        wrk(port, conns, warmup)
        user0, sys0 = cpu_split(server.pid)
        requests = wrk(port, conns, seconds)
        user1, sys1 = cpu_split(server.pid)
        return {"requests": requests, "user_us": 1e6 * (user1 - user0) / requests, "sys_us": 1e6 * (sys1 - sys0) / requests}
    finally: stop(server)


def read_counts(path):
    time.sleep(0.2)
    return {k: int(v) for k, v in (line.split() for line in Path(path).read_text().splitlines())}


def instrumented_run(binary, lib, work, conns, warmup, seconds):
    counts_path, prof_path = work / "counts.txt", work / "prof.txt"
    server, port = start(binary, {"LD_PRELOAD": str(lib), "COUNT_OUT": str(counts_path), "PROF_OUT": str(prof_path)})
    try:
        wrk(port, conns, warmup)
        server.send_signal(signal.SIGUSR1)
        before = read_counts(counts_path)
        server.send_signal(signal.SIGUSR2)
        requests = wrk(port, conns, seconds)
        server.send_signal(signal.SIGUSR2)
        server.send_signal(signal.SIGUSR1)
        after = read_counts(counts_path)
        time.sleep(0.5)
        samples = prof_path.read_text().splitlines()
    finally: stop(server)
    return requests, {k: after[k] - before[k] for k in after}, samples


def symbolize(binary, samples):
    """Counts samples per function: the program's own functions through addr2line, libraries through dladdr's names."""
    by_function, by_module = collections.Counter(), collections.Counter()
    exe = os.path.realpath(binary)
    own = [int(line.split()[1], 16) for line in samples if os.path.realpath(line.split()[0]) == exe]
    names = {}
    if own:
        unique = sorted(set(own))
        out = subprocess.run(["addr2line", "-f", "-C", "-e", str(binary)] + [hex(a) for a in unique], capture_output=True, text=True).stdout.splitlines()
        names = {a: out[2 * i] for i, a in enumerate(unique)}
    for line in samples:
        module, offset, name = line.split(" ", 2)
        label = Path(module).name
        if os.path.realpath(module) == exe:
            label = "the server's own code"
            name = names.get(int(offset, 16), "?")
        by_module[label] += 1
        by_function[(label, name)] += 1
    return by_module, by_function


def short(name, width=88):
    name = re.sub(r"boost::asio::", "asio::", name)
    name = re.sub(r"boost::beast::", "beast::", name)
    name = re.sub(r"(ieum::itda::)", "itda::", name)
    return name if len(name) <= width else name[: width - 3] + "..."


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True, help="the cmake build directory of bench/ (contains cpp/)")
    parser.add_argument("--out", type=Path, default=ROOT / "docs/benchmarks/raw")
    parser.add_argument("--connections", type=int, default=64)
    parser.add_argument("--seconds", type=int, default=5)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--servers", nargs="+", default=list(SERVERS))
    args = parser.parse_args()
    build = args.build_dir.resolve()
    work = build / "profile"
    work.mkdir(parents=True, exist_ok=True)
    lib = work / "libcount.so"
    sh("gcc", "-shared", "-fPIC", "-O2", "-o", str(lib), str(BENCH / "profile/count.c"), "-ldl")
    result = {"config": {"connections": args.connections, "seconds": args.seconds, "warmup": args.warmup, "repeats": args.repeats}, "servers": {}}
    for name in args.servers:
        binary = build / SERVERS[name]
        runs = [clean_run(binary, args.connections, args.warmup, args.seconds) for _ in range(args.repeats)]
        clean = {k: statistics.median(r[k] for r in runs) for k in ("user_us", "sys_us")} | {"rps": statistics.median(r["requests"] for r in runs) / args.seconds}
        requests, counts, samples = instrumented_run(binary, lib, work, args.connections, args.warmup, args.seconds)
        by_module, by_function = symbolize(binary, samples)
        total = sum(by_module.values())
        entry = {"cpu_us_per_request": clean, "calls_per_request": {k: round(v / requests, 3) for k, v in counts.items() if v and not k.startswith("size_")},
                 "allocation_sizes_per_request": {k[5:]: round(v / requests, 3) for k, v in counts.items() if v and k.startswith("size_") and v / requests >= 0.05}, "samples": total,
                 "share_by_module": {m: round(c / total, 4) for m, c in by_module.most_common()}, "top_functions": [[m, short(f), round(c / total, 4)] for (m, f), c in by_function.most_common(25)]}
        result["servers"][name] = entry
        print(f"\n== {name}: {clean['rps']:,.0f} req/s, user {clean['user_us']:.2f} us + kernel {clean['sys_us']:.2f} us per request")
        print("calls per request:", {k: v for k, v in entry["calls_per_request"].items()})
        print("allocation sizes (bytes: per request):", entry["allocation_sizes_per_request"])
        print("samples by module:", {m: f"{s:.1%}" for m, s in entry["share_by_module"].items()})
        for m, f, s in entry["top_functions"][:14]: print(f"  {s:6.1%}  [{m}] {f}")
    args.out.mkdir(parents=True, exist_ok=True)
    path = args.out / f"profile-{time.strftime('%Y%m%d-%H%M%S')}.json"
    path.write_text(json.dumps(result, ensure_ascii=False, indent=1))
    print("\nwrote", path)


if __name__ == "__main__": main()
