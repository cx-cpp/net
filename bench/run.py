#!/usr/bin/env python3
"""Build all servers, benchmark them, and write raw JSON plus a Markdown report."""
import argparse, datetime, hashlib, json, os, platform, re, resource, socket, statistics, subprocess, time
from pathlib import Path

BENCH = Path(__file__).resolve().parent
ROOT = BENCH.parent
SERVER_CPU, LOAD_CPUS = "0", "1-4"
HTTP = {"itda": "cpp/itda_http", "Boost.Beast": "cpp/beast_http", "Drogon": "cpp/drogon_http", "Go net/http": "go_http", "Rust hyper": "rust/release/hyper_http"}
ECHO = {"itda": "cpp/itda_echo", "Boost.Asio": "cpp/asio_echo", "Go net": "go_echo", "Rust tokio": "rust/release/tokio_echo"}
LUA = """done = function(s, l, r)
  local e = s.errors
  io.write(string.format('RESULT {"rps": %f, "p50_us": %d, "p99_us": %d, "errors": %d}\\n', s.requests / (s.duration / 1e6), l:percentile(50), l:percentile(99), e.connect + e.read + e.write + e.status + e.timeout))
end
"""
CRLF = "\r\n"


def sh(*cmd, **kw): return subprocess.run(cmd, check=True, capture_output=True, text=True, timeout=600, **kw).stdout.strip()


def build(out):
    sh("cmake", "-S", str(BENCH), "-B", str(out / "cpp"), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release")
    sh("cmake", "--build", str(out / "cpp"))
    for name in ("http", "echo", "load"): sh("go", "build", "-o", str(out / f"go_{name}"), f"./{name}", cwd=BENCH / "go")
    sh("cargo", "build", "--release", "--locked", "--manifest-path", str(BENCH / "rust/Cargo.toml"), "--target-dir", str(out / "rust"))


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def start(binary):
    port = free_port()
    server = subprocess.Popen(["taskset", "-c", SERVER_CPU, str(binary), str(port)], env=dict(os.environ, GOMAXPROCS="1"), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=1).close()
            return server, port
        except OSError: time.sleep(0.05)
    stop(server)
    raise RuntimeError(f"{binary} did not start")


def stop(server):
    server.kill()
    server.wait()


def cpu_seconds(pid):
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def peak_rss_mib(pid): return int(re.search(r"VmHWM:\s+(\d+)", Path(f"/proc/{pid}/status").read_text())[1]) / 1024


def load(out, kind, port, conns, seconds):
    if kind == "http":
        text = sh("taskset", "-c", LOAD_CPUS, "wrk", "-t4", f"-c{conns}", f"-d{seconds}s", "-s", str(out / "report.lua"), f"http://127.0.0.1:{port}/")
        return json.loads(re.search(r"^RESULT (.*)$", text, re.M)[1])
    return json.loads(sh("taskset", "-c", LOAD_CPUS, str(out / "go_load"), "-addr", f"127.0.0.1:{port}", "-c", str(conns), "-d", f"{seconds}s", "-size", "64"))


def measure(out, kind, binary, conns, warmup, seconds):
    server, port = start(out / binary)
    try:
        load(out, kind, port, conns, warmup)
        before, children, began = cpu_seconds(server.pid), resource.getrusage(resource.RUSAGE_CHILDREN), time.monotonic()
        result = load(out, kind, port, conns, seconds)
        wall, after = time.monotonic() - began, resource.getrusage(resource.RUSAGE_CHILDREN)
        if server.poll() is not None: raise RuntimeError(f"{binary} exited during the test")
        result["server_cpu_pct"] = 100 * (cpu_seconds(server.pid) - before) / wall
        result["load_cpu_pct"] = 100 * (after.ru_utime + after.ru_stime - children.ru_utime - children.ru_stime) / wall
        result["peak_rss_mib"] = peak_rss_mib(server.pid)
        return result
    finally: stop(server)


def sample_response(out, binary):
    server, port = start(out / binary)
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=2) as s:
            s.sendall(f"GET / HTTP/1.1{CRLF}Host: 127.0.0.1{CRLF}{CRLF}".encode())
            data = b""
            while b"hello, world\n" not in data:
                chunk = s.recv(4096)
                if not chunk: raise RuntimeError(f"{binary}: bad response {data!r}")
                data += chunk
        return data.decode()
    finally: stop(server)


def environment():
    cpu = re.search(r"model name\s*:\s*(.*)", Path("/proc/cpuinfo").read_text())[1]
    memory = int(re.search(r"MemTotal:\s+(\d+)", Path("/proc/meminfo").read_text())[1]) / 1024 / 1024
    lock = (BENCH / "rust/Cargo.lock").read_text()
    def crate(name): return re.search(rf'name = "{name}"\nversion = "([^"]+)"', lock)[1]
    def package(name): return sh("dpkg-query", "-W", "-f=${Version}", name)
    sources = b"".join(p.read_bytes() for d in ("include", "src") for p in sorted((ROOT / d).rglob("*")) if p.is_file())
    return {
        "CPU": cpu, "vCPU": str(os.cpu_count()), "메모리": f"{memory:.1f} GiB", "가상화": subprocess.run(["systemd-detect-virt"], capture_output=True, text=True).stdout.strip(),
        "OS": platform.freedesktop_os_release()["PRETTY_NAME"], "커널": platform.release(),
        "GCC": sh("g++", "-dumpfullversion"), "Go": sh("go", "env", "GOVERSION"), "Rust": sh("rustc", "--version"),
        "Boost (Asio, Beast)": package("libboost-dev"), "Drogon": package("libdrogon-dev"), "hyper": crate("hyper"), "tokio": crate("tokio"),
        "wrk": package("wrk"), "itda 소스 해시 (include, src)": hashlib.sha256(sources).hexdigest()[:12],
    }


def table(runs, kind, conns, servers):
    rows = []
    for name in servers:
        got = [r for r in runs if (r["kind"], r["connections"], r["server"]) == (kind, conns, name)]
        med = {k: statistics.median(r[k] for r in got) for k in ("rps", "p50_us", "p99_us", "server_cpu_pct", "load_cpu_pct", "peak_rss_mib")}
        low, high = min(r["rps"] for r in got), max(r["rps"] for r in got)
        cells = [name, f"{med['rps']:,.0f} ({low:,.0f}–{high:,.0f})", f"{med['p50_us'] / 1000:.2f}", f"{med['p99_us'] / 1000:.2f}", f"{med['server_cpu_pct']:.0f}%", f"{med['load_cpu_pct']:.0f}%", f"{med['peak_rss_mib']:.1f}", str(sum(r["errors"] for r in got))]
        rows.append((med["rps"], "| " + " | ".join(cells) + " |"))
    header = ["| 서버 | 처리량 (req/s) | p50 (ms) | p99 (ms) | 서버 CPU | 부하 CPU | 최대 메모리 (MiB) | 오류 |", "|---|---|---|---|---|---|---|---|"]
    return header + [row for _, row in sorted(rows, reverse=True)]


def chart(title, panels, unit, digits=0):
    """Horizontal bars in side-by-side panels on one scale; itda in blue, the others in gray. panels: [(heading, [(name, value)])]."""
    label, bar, row, top, width = 100, 250, 26, 58, 420
    high = max(v for _, rows in panels for _, v in rows)
    height = top + row * max(len(rows) for _, rows in panels) + 10
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width * len(panels)}" height="{height}" viewBox="0 0 {width * len(panels)} {height}" font-family="sans-serif" font-size="12">',
           f'<rect width="100%" height="100%" fill="#fcfcfb"/>', f'<text x="12" y="22" font-size="14" font-weight="bold" fill="#0b0b0b">{title} ({unit})</text>']
    for i, (heading, rows) in enumerate(panels):
        x = i * width + label
        out.append(f'<text x="{x}" y="46" fill="#52514e">{heading}</text>')
        out.append(f'<line x1="{x}" y1="{top - 4}" x2="{x}" y2="{height - 8}" stroke="#c3c2b7"/>')
        for j, (name, value) in enumerate(rows):
            y, length = top + j * row, max(bar * value / high, 1)
            r = min(4, length)
            out.append(f'<text x="{x - 6}" y="{y + 13}" text-anchor="end" fill="#0b0b0b">{name}</text>')
            out.append(f'<path d="M{x} {y}h{length - r:.1f}q{r} 0 {r} {r}v{18 - 2 * r}q0 {r} {-r} {r}H{x}z" fill="{"#2a78d6" if name == "itda" else "#b4b2aa"}"><title>{name}: {value:,.{digits}f} {unit}</title></path>')
            out.append(f'<text x="{x + length + 6:.1f}" y="{y + 13}" fill="#52514e">{value:,.{digits}f}</text>')
    return "\n".join(out + ["</svg>", ""])


def charts(data):
    """{file name: SVG} of the medians in data."""
    out = {}
    for kind, title, servers in (("http", "HTTP/1.1", HTTP), ("echo", "TCP echo", ECHO)):
        for key, metric, unit, scale, digits, best_first in (("rps", "처리량", "req/s", 1, 0, True), ("p99_us", "p99 지연", "ms", 0.001, 2, False)):
            panels = []
            for conns in data["config"]["connections"]:
                rows = [(n, statistics.median(r[key] for r in data["runs"] if (r["kind"], r["connections"], r["server"]) == (kind, conns, n)) * scale) for n in servers]
                panels.append((f"연결 {conns}개", sorted(rows, key=lambda row: row[1], reverse=best_first)))
            out[f"{kind}-{key.split('_')[0]}.svg"] = chart(f"{title} {metric}", panels, unit, digits)
    return out


def write_report(out, data):
    (out / "charts").mkdir(parents=True, exist_ok=True)
    for name, svg in charts(data).items(): (out / "charts" / name).write_text(svg)
    (out / "results.md").write_text(report(data))


def report(data):
    c = data["config"]
    lines = ["# 벤치마크 결과", "", f"측정 시각: {data['date']} · 원본: [{data['raw']}]({data['raw']}) · 이 문서는 `bench/run.py`가 생성합니다.", "",
        "p50과 p99는 응답 시간을 짧은 것부터 줄 세웠을 때 50%와 99% 위치의 값입니다. p99 = 99%의 요청이 이 시간 안에 끝났다는 뜻이고, 느린 1%가 얼마나 느린지는 나타나지 않습니다.", "",
        "본 문서는 itda와 다른 HTTP 서버, TCP echo 서버를 단일 스레드 조건에서 측정한 결과입니다.", "",
        "## 비교 대상", "", "| 종류 | itda와 비교한 대상 |", "|---|---|",
        "| HTTP/1.1 | Boost.Beast, Drogon, Go `net/http`, Rust `hyper` |", "| TCP echo | Boost.Asio, Go `net`, Rust `tokio` |", "",
        "## 측정 방법", "",
        f"- 서버는 `taskset`으로 vCPU {SERVER_CPU}에 고정하고, 부하 생성기는 vCPU {LOAD_CPUS}에서 실행합니다.",
        "- 서버는 단일 실행 스레드: Asio/Beast `io_context(1)`, Drogon `setThreadNum(1)`(accept 루프는 별도), Go `GOMAXPROCS=1`, tokio `current_thread`를 사용합니다.",
        *([f"- 측정이 중단되어 {data['resumed']}번 이어서 실행했습니다. 회차마다 서버를 번갈아 측정하므로 중앙값의 의미는 유지됩니다."] if data.get("resumed") else []),
        f"- 측정마다 서버를 새로 시작, 준비 운전 {c['warmup']}초 후 {c['seconds']}초 측정, {c['repeats']}회 반복합니다. 서버 순서는 회차마다 순환합니다.",
        "- 값은 중앙값입니다. 처리량의 괄호는 최소–최대입니다.",
        *[f"- {n}" for n in data.get("notes", [])],
        f"- 동시 연결 {', '.join(map(str, c['connections']))}개, 연결마다 응답을 받은 뒤 다음 요청 (pipelining 없음)의 조건입니다.",
        "- HTTP: `wrk -t4`, `GET /`, keep-alive, 응답 본문 `hello, world\\n` 13바이트, Date와 Server 헤더를 제거합니다.",
        "- TCP echo: `bench/go/load`, 64바이트 왕복, 서버 읽기 버퍼는 4096바이트입니다.",
        "- 빌드: C++ CMake Release, Go 기본 빌드, Rust release + LTO입니다.",
        "- 서버 CPU 100%는 코어 하나를 다 쓴 상태, 부하 CPU의 최댓값은 400%입니다.",
        "- 최대 메모리는 서버 프로세스의 VmHWM입니다.", "", "## 환경", "", "| 항목 | 값 |", "|---|---|"]
    lines += [f"| {k} | {v} |" for k, v in data["environment"].items()]
    for kind, title, servers in (("http", "HTTP/1.1", HTTP), ("echo", "TCP echo", ECHO)):
        for conns in c["connections"]:
            lines += ["", f"## {title}, 연결 {conns}개", ""] + table(data["runs"], kind, conns, servers)
        lines += ["", f"![{title} 처리량](charts/{kind}-rps.svg)", "", f"![{title} p99 지연](charts/{kind}-p99.svg)"]
    lines += ["", "## HTTP 응답 크기", "", "| 서버 | 응답 전체 바이트 | 헤더 |", "|---|---|---|"]
    for name, text in data["responses"].items():
        headers = [line.split(":")[0] for line in text.split(CRLF + CRLF)[0].split(CRLF)[1:]]
        lines.append(f"| {name} | {len(text)} | {', '.join(headers)} |")
    lines += ["", "## 비교할 때 주의할 점", "",
        "- 가상 머신의 loopback에서 서버와 부하 생성기를 함께 돌린 **상대 비교**이며 실제 네트워크 성능이 아닙니다.",
        "- vCPU가 물리 코어에 고정됐는지는 VM 안에서 확인하지 않았습니다.",
        "- 기능 범위가 다름: itda HTTP는 라우터를 거치지 않는 `serve` 핸들러로 측정하며, TLS는 사용하지 않습니다.",
        "- 타임아웃 설정이 다름: itda HTTP는 기본값, Beast는 읽기 전 30초 설정, Drogon·Go·hyper는 라이브러리 기본값, echo 서버는 모두 설정하지 않았습니다.",
        "- 소켓 옵션(`TCP_NODELAY` 등)은 맞추지 않고 각 라이브러리의 기본값을 사용합니다.",
        "- 두 부하 생성기는 closed-loop라 서버 정지 시간이 지연에 적게 반영됩니다(coordinated omission).",
        "- 서버 CPU가 100%에 크게 못 미치는 항목은 서버 한계가 아니라 부하 생성기의 영향일 수 있습니다.",
        "- Ubuntu 패키지와 고정한 버전이라 각 라이브러리의 최신 버전 성능과 다를 수 있습니다.",
        "", "## 재현", "", "```sh", "python3 libs/itda/bench/run.py", "```", ""]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build-bench")
    parser.add_argument("--out", type=Path, default=ROOT / "docs/benchmarks")
    parser.add_argument("--seconds", type=int, default=10)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--connections", type=int, nargs="+", default=[64, 512])
    parser.add_argument("--resume", type=Path, help="raw JSON of an interrupted run to continue")
    parser.add_argument("--report", type=Path, help="only regenerate results.md from a raw JSON")
    args = parser.parse_args()
    if args.report:
        write_report(args.out, json.loads(args.report.read_text()))
        return
    out = args.build_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)
    (args.out / "raw").mkdir(parents=True, exist_ok=True)
    build(out)
    (out / "report.lua").write_text(LUA)
    if args.resume:
        data = json.loads(args.resume.read_text())
        data["resumed"] = data.get("resumed", 0) + 1
        raw, args.repeats, args.connections = data["raw"], data["config"]["repeats"], data["config"]["connections"]
        args.seconds, args.warmup = data["config"]["seconds"], data["config"]["warmup"]
    else:
        now = datetime.datetime.now().astimezone()
        raw = f"raw/{now:%Y%m%d-%H%M%S}.json"
        config = {"seconds": args.seconds, "warmup": args.warmup, "repeats": args.repeats, "connections": args.connections}
        data = {"date": now.isoformat(timespec="seconds"), "raw": raw, "environment": environment(), "config": config, "responses": {n: sample_response(out, b) for n, b in HTTP.items()}, "runs": []}
    done = {(r["repeat"], r["kind"], r["connections"], r["server"]) for r in data["runs"]}
    for repeat in range(args.repeats):
        for kind, servers in (("http", HTTP), ("echo", ECHO)):
            for conns in args.connections:
                names = list(servers)
                shift = repeat % len(names)
                for name in names[shift:] + names[:shift]:
                    if (repeat, kind, conns, name) in done: continue
                    result = measure(out, kind, servers[name], conns, args.warmup, args.seconds)
                    data["runs"].append({"kind": kind, "server": name, "connections": conns, "repeat": repeat, **result})
                    (args.out / raw).write_text(json.dumps(data, ensure_ascii=False, indent=1))
                    print(f"run {repeat + 1} {kind} c={conns} {name}: {result['rps']:,.0f} req/s, errors {result['errors']}", flush=True)
    write_report(args.out, data)
    print("wrote", args.out / "results.md")


if __name__ == "__main__": main()
