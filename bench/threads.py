#!/usr/bin/env python3
"""Multi-threaded HTTP comparison: each server runs with 1..N threads on N dedicated vCPUs; wrk uses other vCPUs."""
import argparse, datetime, json, os, re, resource, socket, statistics, subprocess, time
from pathlib import Path
from run import BENCH, LUA, cpu_seconds, environment, free_port, peak_rss_mib, sh, stop

ROOT = BENCH.parent
LOAD_CPUS, LOAD_THREADS = "3-5", 3
# name -> (binary, extra arguments after <port> <threads>)
SERVERS = {
    "itda": ("cpp/itda_http_mt", []),
    "Boost.Beast, one io_context shared": ("cpp/beast_http_mt", ["shared"]),
    "Boost.Beast, io_context per thread + SO_REUSEPORT": ("cpp/beast_http_mt", ["reuseport"]),
    "Drogon": ("cpp/drogon_http", []),
    "Go net/http": ("go_http", []),
}


def build(out):
    sh("cmake", "-S", str(BENCH), "-B", str(out / "cpp"), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release")
    sh("cmake", "--build", str(out / "cpp"))
    sh("go", "build", "-o", str(out / "go_http"), "./http", cwd=BENCH / "go")


def start(binary, extra, threads):
    port = free_port()
    cpus = f"0-{threads - 1}"
    args = [str(binary), str(port)] + ([] if binary.name == "go_http" else [str(threads)]) + extra # Go takes its thread count from GOMAXPROCS
    server = subprocess.Popen(["taskset", "-c", cpus, *args], env=dict(os.environ, GOMAXPROCS=str(threads)), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=1).close()
            return server, port
        except OSError: time.sleep(0.05)
    stop(server)
    raise RuntimeError(f"{binary} did not start")


def wrk(out, port, conns, seconds):
    text = sh("taskset", "-c", LOAD_CPUS, "wrk", f"-t{LOAD_THREADS}", f"-c{conns}", f"-d{seconds}s", "-s", str(out / "report.lua"), f"http://127.0.0.1:{port}/")
    return json.loads(re.search(r"^RESULT (.*)$", text, re.M)[1])


def measure(out, name, threads, conns, warmup, seconds):
    binary, extra = SERVERS[name]
    server, port = start(out / binary, extra, threads)
    try:
        wrk(out, port, conns, warmup)
        before, children, began = cpu_seconds(server.pid), resource.getrusage(resource.RUSAGE_CHILDREN), time.monotonic()
        result = wrk(out, port, conns, seconds)
        wall, after = time.monotonic() - began, resource.getrusage(resource.RUSAGE_CHILDREN)
        if server.poll() is not None: raise RuntimeError(f"{name} exited during the test")
        result["server_cpu_pct"] = 100 * (cpu_seconds(server.pid) - before) / wall
        result["load_cpu_pct"] = 100 * (after.ru_utime + after.ru_stime - children.ru_utime - children.ru_stime) / wall
        result["peak_rss_mib"] = peak_rss_mib(server.pid)
        return result
    finally: stop(server)


def report(data):
    cfg, runs = data["config"], data["runs"]
    counts = cfg["threads"]
    lines = ["# 멀티스레드 HTTP 비교", "",
             f"측정 시각: {data['date']} · 원본: [{data['raw']}]({data['raw']}) · 이 문서는 `bench/threads.py`가 생성합니다.", "",
             f"서버는 `taskset`으로 vCPU 0..N-1에 고정하고(N은 스레드 수), 부하 생성기 `wrk -t{LOAD_THREADS} -c{cfg['connections']}`는 vCPU {LOAD_CPUS}에서 실행합니다. 응답은 `hello, world\\n` 한 가지이고, 서버마다 {cfg['repeats']}회 측정해 중앙값(최소–최대)을 적었습니다. 측정 {cfg['seconds']}초, 준비 {cfg['warmup']}초.", "",
             "p50과 p99는 응답 시간을 짧은 것부터 줄 세웠을 때 50%와 99% 위치의 값입니다. p99 = 99%의 요청이 이 시간 안에 끝났다는 뜻이고, 느린 1%가 얼마나 느린지는 나타나지 않습니다. 자세한 설명과 읽을 때의 주의점은 [학습 문서 8장](../learn/08-benchmarking.md)에 있습니다.", "",
             "## 환경", "", "| 항목 | 값 |", "|---|---|"] + [f"| {k} | {v} |" for k, v in data["environment"].items()] + ["", "## 처리량 (req/s)", "",
             "| 서버 | " + " | ".join(f"{n}스레드" for n in counts) + " | 1스레드 대비 " + f"{counts[-1]}스레드 |", "|---|" + "---|" * (len(counts) + 1)]
    def med(name, n, key): return [r[key] for r in runs if r["server"] == name and r["threads"] == n]
    for name in SERVERS:
        cells = []
        for n in counts:
            v = med(name, n, "rps")
            cells.append(f"{statistics.median(v):,.0f} ({min(v):,.0f}–{max(v):,.0f})" if v else "-")
        one, last = med(name, counts[0], "rps"), med(name, counts[-1], "rps")
        lines.append(f"| {name} | " + " | ".join(cells) + f" | {statistics.median(last) / statistics.median(one):.2f}배 |" if one and last else f"| {name} | " + " | ".join(cells) + " | - |")
    limited = [f"{name} {n}스레드 ({statistics.median(med(name, n, 'load_cpu_pct')):.0f}%)" for name in SERVERS for n in counts if med(name, n, "load_cpu_pct") and statistics.median(med(name, n, "load_cpu_pct")) >= 0.9 * LOAD_THREADS * 100]
    lines += ["", "부하 생성기 CPU가 최대의 90% 이상이라 한계에 가까운 칸 (이 칸의 서버 처리량은 서버 한계가 아니라 하한입니다): " + (", ".join(limited) if limited else "없음")]
    for key, title, fmt in (("p99_us", "p99 지연 (ms)", lambda x: f"{x / 1000:.2f}"), ("server_cpu_pct", "서버 CPU 사용률 (%, 100이 코어 1개)", lambda x: f"{x:.0f}"), ("load_cpu_pct", f"부하 생성기 CPU 사용률 (%, vCPU {LOAD_CPUS}, 최대 {LOAD_THREADS * 100})", lambda x: f"{x:.0f}"), ("peak_rss_mib", "최대 메모리 (MiB)", lambda x: f"{x:.1f}")):
        lines += ["", f"## {title}", "", "| 서버 | " + " | ".join(f"{n}스레드" for n in counts) + " |", "|---|" + "---|" * len(counts)]
        for name in SERVERS:
            lines.append(f"| {name} | " + " | ".join((fmt(statistics.median(med(name, n, key))) if med(name, n, key) else "-") for n in counts) + " |")
    errors = sum(r["errors"] for r in runs)
    lines += ["", f"오류 합계: {errors}", "", "## 구조", "",
              "- itda: `http::run({.threads = N})`. 스레드마다 이벤트 루프와 `SO_REUSEPORT` 리스너",
              "- Boost.Beast, shared: `io_context` 하나를 N개 스레드가 `run()`. Asio의 일반적인 멀티스레드 방식",
              "- Boost.Beast, per thread: 스레드마다 `io_context(1)`과 `SO_REUSEPORT` 리스너. itda와 같은 구조",
              "- Drogon: `setThreadNum(N)`. Go: `GOMAXPROCS=N`", "",
              "## 해석할 때 주의", "",
              "- 부하 생성기가 vCPU 3개를 쓰므로 서버가 3스레드일 때 한계가 서버인지 부하 쪽인지 가르기 어렵습니다. 부하 생성기 CPU 사용률이 최대에 가까우면 서버 수치는 하한입니다",
              "- vCPU 6개짜리 가상 머신의 loopback 측정입니다. 절대값보다 서버끼리의 상대 차이와 스레드 수에 따른 증가를 보세요",
              "- 기능 범위가 다릅니다: itda는 타임아웃, 요청 크기 제한, 연결 수 제한이 기본으로 켜져 있고 Beast는 읽기 전 30초 타임아웃만 있습니다",
              "- Rust hyper는 이 비교에 넣지 않았습니다 (단일 스레드 런타임으로만 구성되어 있음)", "",
              "## 재현", "", "```sh", "python3 libs/itda/bench/threads.py", "```", ""]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-bench")
    parser.add_argument("--out", type=Path, default=ROOT / "docs/benchmarks")
    parser.add_argument("--seconds", type=int, default=10)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--connections", type=int, default=96)
    parser.add_argument("--threads", type=int, nargs="+", default=[1, 2, 3])
    parser.add_argument("--report", type=Path, help="only regenerate threads.md from a raw JSON")
    args = parser.parse_args()
    if args.report:
        (args.out / "threads.md").write_text(report(json.loads(args.report.read_text())))
        return
    out = args.build_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    (args.out / "raw").mkdir(parents=True, exist_ok=True)
    build(out)
    (out / "report.lua").write_text(LUA)
    now = datetime.datetime.now().astimezone()
    raw = f"raw/threads-{now:%Y%m%d-%H%M%S}.json"
    config = {"seconds": args.seconds, "warmup": args.warmup, "repeats": args.repeats, "connections": args.connections, "threads": args.threads}
    data = {"date": now.isoformat(timespec="seconds"), "raw": raw, "environment": environment(), "config": config, "runs": []}
    for repeat in range(args.repeats):
        for n in args.threads:
            names = list(SERVERS)
            shift = repeat % len(names)
            for name in names[shift:] + names[:shift]:
                result = measure(out, name, n, args.connections, args.warmup, args.seconds)
                data["runs"].append({"server": name, "threads": n, "repeat": repeat, **result})
                (args.out / raw).write_text(json.dumps(data, ensure_ascii=False, indent=1))
                print(f"run {repeat + 1} threads={n} {name}: {result['rps']:,.0f} req/s, errors {result['errors']}, load cpu {result['load_cpu_pct']:.0f}%", flush=True)
    (args.out / "threads.md").write_text(report(data))
    print("wrote", args.out / "threads.md")


if __name__ == "__main__": main()
