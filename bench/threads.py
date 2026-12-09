#!/usr/bin/env python3
"""Multi-threaded comparison (HTTP and TCP echo): each server runs with 1..N threads on N dedicated vCPUs; the load generator uses other vCPUs."""
import argparse, datetime, json, os, re, resource, socket, statistics, subprocess, time
from pathlib import Path
from run import BENCH, LUA, cpu_seconds, environment, free_port, peak_rss_mib, sh, stop

ROOT = BENCH.parent
# kind -> (vCPUs of the load generator, its thread count, server thread counts). HTTP leaves 3 vCPUs for wrk; the Go echo load generator needs 4 so echo only goes to 2 server threads.
KINDS = {"http": ("3-5", 3, [1, 2, 3]), "echo": ("2-5", 4, [1, 2])}
# kind -> name -> (binary, extra arguments after <port> <threads>, takes the thread count as an argument)
SERVERS = {
    "http": {
        "itda": ("cpp/itda_http_mt", [], True),
        "Boost.Beast, one io_context shared": ("cpp/beast_http_mt", ["shared"], True),
        "Boost.Beast, io_context per thread + SO_REUSEPORT": ("cpp/beast_http_mt", ["reuseport"], True),
        "Drogon": ("cpp/drogon_http", [], True),
        "Go net/http": ("go_http", [], False),
        "Rust hyper": ("rust/release/hyper_http", [], True),
    },
    "echo": {
        "itda": ("cpp/itda_echo_mt", [], True),
        "Boost.Asio, one io_context shared": ("cpp/asio_echo_mt", ["shared"], True),
        "Boost.Asio, io_context per thread + SO_REUSEPORT": ("cpp/asio_echo_mt", ["reuseport"], True),
        "Go net": ("go_echo", [], False),
        "Rust tokio": ("rust/release/tokio_echo", [], True),
    },
}
TITLES = {"http": "HTTP/1.1", "echo": "TCP echo"}


def build(out):
    sh("cmake", "-S", str(BENCH), "-B", str(out / "cpp"), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release")
    sh("cmake", "--build", str(out / "cpp"))
    for name in ("http", "echo", "load"): sh("go", "build", "-o", str(out / f"go_{name}"), f"./{name}", cwd=BENCH / "go")
    sh("cargo", "build", "--release", "--locked", "--manifest-path", str(BENCH / "rust/Cargo.toml"), "--target-dir", str(out / "rust"))


def start(binary, extra, takes_threads, threads):
    port = free_port()
    args = [str(binary), str(port)] + ([str(threads)] if takes_threads else []) + extra # Go takes its thread count from GOMAXPROCS
    server = subprocess.Popen(["taskset", "-c", f"0-{threads - 1}", *args], env=dict(os.environ, GOMAXPROCS=str(threads)), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=1).close()
            return server, port
        except OSError: time.sleep(0.05)
    stop(server)
    raise RuntimeError(f"{binary} did not start")


def load(out, kind, port, conns, seconds):
    if kind == "http":
        text = sh("taskset", "-c", KINDS[kind][0], "wrk", f"-t{KINDS[kind][1]}", f"-c{conns}", f"-d{seconds}s", "-s", str(out / "report.lua"), f"http://127.0.0.1:{port}/")
        return json.loads(re.search(r"^RESULT (.*)$", text, re.M)[1])
    return json.loads(sh("taskset", "-c", KINDS[kind][0], str(out / "go_load"), "-addr", f"127.0.0.1:{port}", "-c", str(conns), "-d", f"{seconds}s", "-size", "64"))


def measure(out, kind, name, threads, conns, warmup, seconds):
    binary, extra, takes_threads = SERVERS[kind][name]
    server, port = start(out / binary, extra, takes_threads, threads)
    try:
        load(out, kind, port, conns, warmup)
        before, children, began = cpu_seconds(server.pid), resource.getrusage(resource.RUSAGE_CHILDREN), time.monotonic()
        result = load(out, kind, port, conns, seconds)
        wall, after = time.monotonic() - began, resource.getrusage(resource.RUSAGE_CHILDREN)
        if server.poll() is not None: raise RuntimeError(f"{name} exited during the test")
        result["server_cpu_pct"] = 100 * (cpu_seconds(server.pid) - before) / wall
        result["load_cpu_pct"] = 100 * (after.ru_utime + after.ru_stime - children.ru_utime - children.ru_stime) / wall
        result["peak_rss_mib"] = peak_rss_mib(server.pid)
        return result
    finally: stop(server)


def report(data):
    cfg, runs = data["config"], data["runs"]
    kinds = [k for k in SERVERS if any(r["kind"] == k for r in runs)]
    def med(kind, name, n, key): return [r[key] for r in runs if (r["kind"], r["server"], r["threads"]) == (kind, name, n)]
    def head(counts): return "| 서버 | " + " | ".join(f"{n}스레드" for n in counts) + " |", "|---|" + "---|" * len(counts)
    note = "p50과 p99는 응답 시간을 짧은 것부터 줄 세웠을 때 50%와 99% 위치의 값입니다. p99 = 99%의 요청이 이 시간 안에 끝났다는 뜻이고, 느린 1%가 얼마나 느린지는 나타나지 않습니다. 자세한 설명과 읽을 때의 주의점은 [학습 문서 8장](../learn/08-benchmarking.md)에 있습니다."
    lines = ["# 멀티스레드 비교", "",
             f"측정 시각: {data['date']} · 원본: [{data['raw']}]({data['raw']}) · 이 문서는 `bench/threads.py`가 생성합니다.", "",
             f"서버는 `taskset`으로 vCPU 0..N-1에 고정하고(N은 스레드 수), 부하 생성기는 다른 vCPU에서 실행합니다(HTTP는 vCPU {KINDS['http'][0]}에서 `wrk -t{KINDS['http'][1]}`, echo는 vCPU {KINDS['echo'][0]}에서 `bench/go/load`로 64바이트 왕복. echo의 부하 생성기가 CPU를 더 써서 서버를 2스레드까지만 잼). 연결 {cfg['connections']}개, 서버마다 {cfg['repeats']}회 측정해 중앙값(최소–최대)을 적었습니다. 측정 {cfg['seconds']}초, 준비 {cfg['warmup']}초.", "", note, "",
             "## 환경", "", "| 항목 | 값 |", "|---|---|"] + [f"| {k} | {v} |" for k, v in data["environment"].items()]
    limited_all = []
    for kind in kinds:
        names = list(SERVERS[kind])
        load_cpus, load_threads, _ = KINDS[kind]
        counts = cfg["threads"][kind]
        lines += ["", f"# {TITLES[kind]}", "", "## 처리량 (req/s)", "", "| 서버 | " + " | ".join(f"{n}스레드" for n in counts) + f" | 1스레드 대비 {counts[-1]}스레드 |", "|---|" + "---|" * (len(counts) + 1)]
        for name in names:
            cells = []
            for n in counts:
                v = med(kind, name, n, "rps")
                cells.append(f"{statistics.median(v):,.0f} ({min(v):,.0f}–{max(v):,.0f})" if v else "-")
            one, last = med(kind, name, counts[0], "rps"), med(kind, name, counts[-1], "rps")
            lines.append(f"| {name} | " + " | ".join(cells) + (f" | {statistics.median(last) / statistics.median(one):.2f}배 |" if one and last else " | - |"))
        limited = [f"{name} {n}스레드 ({statistics.median(med(kind, name, n, 'load_cpu_pct')):.0f}%)" for name in names for n in counts if med(kind, name, n, "load_cpu_pct") and statistics.median(med(kind, name, n, "load_cpu_pct")) >= 0.9 * load_threads * 100]
        lines += ["", "부하 생성기 CPU가 최대의 90% 이상이라 한계에 가까운 칸 (이 칸의 서버 처리량은 서버 한계가 아니라 하한입니다): " + (", ".join(limited) if limited else "없음")]
        for key, title, fmt in (("p99_us", "p99 지연 (ms)", lambda x: f"{x / 1000:.2f}"), ("server_cpu_pct", "서버 CPU 사용률 (%, 100이 코어 1개)", lambda x: f"{x:.0f}"), ("load_cpu_pct", f"부하 생성기 CPU 사용률 (%, vCPU {load_cpus}, 최대 {load_threads * 100})", lambda x: f"{x:.0f}"), ("peak_rss_mib", "최대 메모리 (MiB)", lambda x: f"{x:.1f}")):
            h, sep = head(counts)
            lines += ["", f"## {title}", "", h, sep]
            for name in names: lines.append(f"| {name} | " + " | ".join((fmt(statistics.median(med(kind, name, n, key))) if med(kind, name, n, key) else "-") for n in counts) + " |")
    errors = sum(r["errors"] for r in runs)
    lines += ["", f"오류 합계: {errors}", "", "## 구조", "",
              "- itda: HTTP는 `http::run({.threads = N})`, echo는 같은 구조를 직접 구성. 스레드마다 이벤트 루프와 `SO_REUSEPORT` 리스너",
              "- Boost.Beast/Asio, shared: `io_context` 하나를 N개 스레드가 `run()`. Asio의 일반적인 멀티스레드 방식",
              "- Boost.Beast/Asio, per thread: 스레드마다 `io_context(1)`과 `SO_REUSEPORT` 리스너. itda와 같은 구조",
              "- Drogon: `setThreadNum(N)`. Go: `GOMAXPROCS=N`(고루틴 스케줄러)",
              "- Rust hyper, tokio: `worker_threads(N)`인 멀티스레드 런타임. 작업을 훔쳐 가는(work-stealing) 스케줄러이고 `SO_REUSEPORT` 리스너를 따로 두지 않았습니다 (그렇게 하려면 `socket2` 의존성이 필요함). 1스레드는 `current_thread` 런타임", "",
              "## 해석할 때 주의", "",
              "- 부하 생성기가 쓸 수 있는 vCPU가 한정되어 있어서 서버가 빠르면 한계가 서버인지 부하 쪽인지 가르기 어렵습니다. 부하 생성기 CPU 사용률이 최대에 가까운 칸은 위에 표시했고, 그 칸의 서버 수치는 하한입니다",
              "- vCPU 6개짜리 가상 머신의 loopback 측정입니다. 절대값보다 서버끼리의 상대 차이와 스레드 수에 따른 증가를 보세요",
              "- 기능 범위가 다릅니다: itda HTTP는 타임아웃, 요청 크기 제한, 연결 수 제한이 기본으로 켜져 있고 Beast는 읽기 전 30초 타임아웃만 있습니다. echo 서버는 모두 타임아웃이 없습니다",
              "- 서버끼리 스레드 모델이 달라서(고정 스레드 대 작업 훔치기) 같은 스레드 수여도 같은 일을 하는 것은 아닙니다",
              "", "## 재현", "", "```sh", "python3 libs/itda/bench/threads.py", "```", ""]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-bench")
    parser.add_argument("--out", type=Path, default=ROOT / "docs/benchmarks")
    parser.add_argument("--seconds", type=int, default=10)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--connections", type=int, default=96)
    parser.add_argument("--threads", type=int, nargs="+", help="server thread counts for every kind (default: 1 2 3 for http, 1 2 for echo)")
    parser.add_argument("--kinds", nargs="+", default=list(SERVERS), choices=list(SERVERS))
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
    config = {"seconds": args.seconds, "warmup": args.warmup, "repeats": args.repeats, "connections": args.connections, "threads": {k: args.threads or KINDS[k][2] for k in SERVERS}}
    data = {"date": now.isoformat(timespec="seconds"), "raw": raw, "environment": environment(), "config": config, "runs": []}
    for repeat in range(args.repeats):
        for kind in args.kinds:
            for n in args.threads or KINDS[kind][2]:
                names = list(SERVERS[kind])
                shift = repeat % len(names)
                for name in names[shift:] + names[:shift]:
                    result = measure(out, kind, name, n, args.connections, args.warmup, args.seconds)
                    data["runs"].append({"kind": kind, "server": name, "threads": n, "repeat": repeat, **result})
                    (args.out / raw).write_text(json.dumps(data, ensure_ascii=False, indent=1))
                    print(f"run {repeat + 1} {kind} threads={n} {name}: {result['rps']:,.0f} req/s, errors {result['errors']}, load cpu {result['load_cpu_pct']:.0f}%", flush=True)
    (args.out / "threads.md").write_text(report(data))
    print("wrote", args.out / "threads.md")


if __name__ == "__main__": main()
