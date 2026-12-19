#!/usr/bin/env python3
"""Stage measurements of net against the reference floor: raw JSON, a Markdown report and SVG charts."""
import argparse, datetime, json, os, re, signal, socket, statistics, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
DOCS = HERE.parents[1] / "docs" / "benchmarks"
sys.path.insert(0, str(HERE.parent))
from run import chart  # noqa: E402

SERVER_CPU, SERVER_CPUS2, LOAD_CPUS = "1", "1,2", "3-5"
WARMUP, DURATION = 2, 8
NAMES = {"ref": "참조", "epoll": "net", "uring": "net io_uring"}
CORE = ["echo-64-1", "echo-64-64", "echo-64-1024", "echo-64-10000", "plain-64", "plain-1024", "router-64", "json-64", "file-16"]
FULL = CORE + [f"echo-{s}-{c}" for s in (4, 1024) for c in (1, 64, 1024, 10000)] + ["router-1024", "json-1024"]
EVENTS = "cycles,instructions,context-switches,cpu-migrations,cache-misses,branch-misses"


def parse(cell):
    part = cell.split("-")
    return (part[0], int(part[1]), int(part[2])) if part[0] == "echo" else (part[0], 64, int(part[1]))


def servers(mode): return ["ref", "epoll", "uring"] if mode in ("echo", "plain") else ["epoll", "uring"]


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def command(ctx, server, mode, port, threads=1, build=None):
    if server == "ref": return [str(ctx.work / "epoll" / "ref"), mode, str(port)]
    return [str(ctx.work / (build or server) / "server"), mode, str(port), str(threads), str(ctx.work / "file.bin")]


class Server:
    def __init__(self, cmd, port, cpus=SERVER_CPU, stderr=subprocess.DEVNULL):
        self.process = subprocess.Popen(["taskset", "-c", cpus, *cmd], stdout=subprocess.DEVNULL, stderr=stderr)
        for _ in range(200):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=1).close()
                return
            except OSError: time.sleep(0.02)
        self.stop()
        raise RuntimeError(f"{cmd} did not start")

    def stop(self):
        self.process.send_signal(signal.SIGTERM)
        try: self.process.wait(10)
        except subprocess.TimeoutExpired: self.process.kill(); self.process.wait()


def load_command(ctx, mode, port, conns, size=64, rate=0, warmup=WARMUP, duration=DURATION, extra=()):
    proto = "echo" if mode == "echo" else "http"
    return ["taskset", "-c", LOAD_CPUS, str(ctx.work / "epoll" / "load"), "--proto", proto, "--port", str(port), "--conns", str(conns), "--size", str(size),
            "--rate", str(rate), "--warmup", str(warmup), "--duration", str(duration), *extra]


def run_load(cmd):
    done = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
    if done.returncode: raise RuntimeError(done.stderr)
    return json.loads(done.stdout.strip().splitlines()[-1])


def cpu_seconds(pid):
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def status_kib(pid, key): return int(re.search(rf"{key}:\s+(\d+)", Path(f"/proc/{pid}/status").read_text())[1])


def measure(ctx, server, cell, rate):
    mode, size, conns = parse(cell)
    port = free_port()
    running = Server(command(ctx, server, mode, port), port)
    try:
        pid = running.process.pid
        load = subprocess.Popen(load_command(ctx, mode, port, conns, size, rate), stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if load.stderr.readline().strip() != "running": raise RuntimeError("load did not start")
        time.sleep(WARMUP + 0.5)
        window = DURATION - 1.5
        before, began = cpu_seconds(pid), time.monotonic()
        perf = subprocess.run(["perf", "stat", "-x,", "-e", EVENTS, "-p", str(pid), "--", "sleep", str(window)], capture_output=True, text=True, timeout=60)
        cpu, rss = 100 * (cpu_seconds(pid) - before) / (time.monotonic() - began), status_kib(pid, "VmRSS")
        out, err = load.communicate(timeout=120)
        if load.returncode or running.process.poll() is not None: raise RuntimeError(f"{server} {cell}: {err}")
        result = json.loads(out)
        counts = {}
        for line in perf.stderr.splitlines():
            field = line.split(",")
            if len(field) > 3 and field[0].isdigit(): counts[field[2].split(":")[0]] = int(field[0])
        result.update(cpu_pct=cpu, rss_kib=rss, window_s=window, perf=counts)
        requests = result["rps"] * window
        if requests and "cycles" in counts: result["cycles_per_req"] = counts["cycles"] / requests
        return result
    finally: running.stop()


def memory(ctx, server, mode, conns):
    port = free_port()
    running = Server(command(ctx, server, mode, port), port)
    try:
        pid = running.process.pid
        time.sleep(0.5)
        empty = status_kib(pid, "VmRSS")
        load = subprocess.Popen(load_command(ctx, mode, port, conns, extra=("--idle", "9")), stdout=subprocess.PIPE, text=True)
        result = json.loads(load.stdout.readline())
        time.sleep(1)
        before, began = cpu_seconds(pid), time.monotonic()
        time.sleep(6)
        result.update(rss_empty_kib=empty, rss_kib=status_kib(pid, "VmRSS"), idle_cpu_pct=100 * (cpu_seconds(pid) - before) / (time.monotonic() - began))
        load.wait(30)
        return result
    finally: running.stop()


def syscalls(ctx, server, mode, conns):
    port, out = free_port(), ctx.work / "strace.txt"
    running = Server(["strace", "-f", "-c", "-o", str(out), *command(ctx, server, mode, port)], port)
    try: result = run_load(load_command(ctx, mode, port, conns, warmup=0, duration=3))
    finally:
        for child in subprocess.run(["pgrep", "-P", str(running.process.pid)], capture_output=True, text=True).stdout.split(): os.kill(int(child), signal.SIGTERM)
        running.process.wait(30)
    calls = {}
    for line in out.read_text().splitlines():
        field = line.split()
        if len(field) >= 5 and re.fullmatch(r"[\d.]+", field[0]): calls[field[-1]] = int(field[3])
    return {"requests": result["samples"], "calls": calls}


def traced(ctx, mode, conns, rate, path):
    port = free_port()
    with path.open("w") as log:
        running = Server(command(ctx, "epoll", mode, port, build="trace"), port, stderr=log)
        try: result = run_load(load_command(ctx, mode, port, conns, rate=rate, duration=4, extra=("--signal", str(running.process.pid))))
        finally: running.stop()
    text = path.read_text()
    allocs = [int(n) for n in re.findall(r"^allocs (\d+)", text, re.M)]
    found = re.search(r"^IEUM_NET_TRACE (.*)$", text, re.M)
    return {"rps": result["rps"], "allocs_per_req": (allocs[1] - allocs[0]) / (result["rps"] * 4) if len(allocs) == 2 else None, "trace": json.loads(found[1]) if found else None}


def scaled(ctx, server, mode, threads):
    port = free_port()
    running = Server(command(ctx, server, mode, port, threads), port, cpus=SERVER_CPU if threads == 1 else SERVER_CPUS2)
    try: return run_load(load_command(ctx, mode, port, 256))
    finally: running.stop()


def build(work):
    for name, flag in (("epoll", []), ("uring", ["-DIEUM_NET_IOURING=ON"]), ("trace", ["-DIEUM_NET_TRACE=ON"])):
        for cmd in (["cmake", "-S", str(HERE), "-B", str(work / name), "-DCMAKE_BUILD_TYPE=Release", *flag], ["cmake", "--build", str(work / name), "-j6"]):
            subprocess.run(cmd, check=True, capture_output=True, timeout=900)
    if not (work / "file.bin").exists(): (work / "file.bin").write_bytes(os.urandom(1 << 20))


def environment():
    sh = lambda *c: subprocess.run(c, capture_output=True, text=True).stdout.strip()
    return {"cpu": re.search(r"model name\s*:\s*(.*)", Path("/proc/cpuinfo").read_text())[1], "vcpu": os.cpu_count(), "kernel": os.uname().release,
            "virt": sh("systemd-detect-virt"), "gcc": sh("g++", "-dumpfullversion"), "commit": sh("git", "-C", str(HERE), "rev-parse", "--short", "HEAD")}


def collect(ctx):
    data, args = ctx.data, ctx.args
    def keep(table, key, work):
        if key not in data.setdefault(table, {}):
            data[table][key] = work()
            ctx.raw.write_text(json.dumps(data, indent=1))
            print(datetime.datetime.now().strftime("%T"), table, key, flush=True)
    cells = data["config"]["cells"]
    for cell in cells: keep("calibration", cell, lambda: measure(ctx, "epoll", cell, 0)["rps"])
    for cell in cells: data.setdefault("rates", {}).setdefault(cell, [round(data["calibration"][cell] * f) for f in (0.5, 0.8)])
    for rep in range(args.reps):
        for cell in cells:
            order = servers(parse(cell)[0])
            for server in order[rep % len(order):] + order[:rep % len(order)]:
                for name, rate in zip(("max", "r50", "r80"), [0, *data["rates"][cell]]):
                    keep("runs", f"{cell}|{server}|{name}|{rep}", lambda: measure(ctx, server, cell, rate))
    for mode in ("echo", "plain"):
        for server in ("ref", "epoll", "uring"):
            for conns in (1, 1000, 10000): keep("memory", f"{mode}|{server}|{conns}", lambda: memory(ctx, server, mode, conns))
    for mode, conns in (("echo", 1), ("echo", 64), ("echo", 1024), ("plain", 64)):
        for server in ("ref", "epoll", "uring"): keep("syscalls", f"{mode}|{server}|{conns}", lambda: syscalls(ctx, server, mode, conns))
    for mode, conns in (("echo", 1), ("echo", 64), ("echo", 1024), ("plain", 64), ("router", 64), ("json", 64), ("file", 16)):
        keep("trace", f"{mode}|{conns}", lambda: traced(ctx, mode, conns, 0, ctx.work / "trace.log"))
    for rep in range(args.reps):
        for mode in ("echo", "plain"):
            for server in ("epoll", "uring"):
                for threads in (1, 2): keep("scaling", f"{mode}|{server}|{threads}|{rep}", lambda: scaled(ctx, server, mode, threads))
    for server in ("ref", "epoll", "uring"):
        keep("limit", f"{server}|20000", lambda: measure(ctx, server, "echo-64-20000", 0))


def spread(values, digits=0):
    return f"{statistics.median(values):,.{digits}f} ({min(values):,.{digits}f}–{max(values):,.{digits}f})"


def title(cell):
    mode, size, conns = parse(cell)
    what = {"echo": f"TCP echo {size} B", "plain": "HTTP 직접 핸들러", "router": "HTTP 라우터", "json": "HTTP JSON", "file": "HTTP 1 MiB 파일"}[mode]
    return f"{what}, 연결 {conns:,}"


def report(data):
    env, c = data["environment"], data["config"]
    runs = {}
    for key, value in data["runs"].items():
        cell, server, load, _ = key.split("|")
        runs.setdefault((cell, server, load), []).append(value)
    med = lambda group, key: statistics.median(r[key] for r in group)
    lines = ["# 성능 기준선", "", f"측정 시각 {data['date']} · 커밋 `{env['commit']}` · 원본 [raw/{data['raw']}](raw/{data['raw']}) · 이 문서는 `bench/perf/run.py`가 생성합니다.", "",
             f"{env['cpu']}, vCPU {env['vcpu']}({env['virt']} 가상 머신), Linux {env['kernel']}, GCC {env['gcc']}, loopback. 서버는 CPU {SERVER_CPU}, 부하 생성기는 CPU {LOAD_CPUS}에 고정했습니다. "
             f"준비 {WARMUP}초 뒤 {DURATION}초를 재고, {c['reps']}회의 중앙값(최소–최대)을 적었습니다. **참조**는 라이브러리 없이 만든 단일 스레드 epoll 서버(`bench/perf/ref.cpp`)입니다.", "",
             "절대값이 아니라 전후 비교와 서버끼리의 비교에 쓰는 값입니다. 처리량과 사이클의 약 5% 이하 차이는 노이즈로 봅니다. 개방형 부하의 p99와 p99.9는 이 환경에서 크게 흔들려 판정에 쓰지 않습니다([분석](perf-findings.md)). p99.9는 표본이 10만 개보다 적으면 적지 않습니다.", ""]
    lines += ["## 최대 처리량 (닫힌 루프)", "", "![처리량](charts/perf-throughput.svg)", "", "| 워크로드 | 서버 | 처리량 (req/s) | 참조 대비 | 서버 CPU (%) | 요청당 사이클 | 오류 |", "|---|---|---|---|---|---|---|"]
    for cell in c["cells"]:
        base = med(runs[cell, "ref", "max"], "rps") if (cell, "ref", "max") in runs else None
        for server in servers(parse(cell)[0]):
            group = runs[cell, server, "max"]
            ratio = f"{100 * med(group, 'rps') / base:.0f}%" if base else "—"
            lines.append(f"| {title(cell)} | {NAMES[server]} | {spread([r['rps'] for r in group])} | {ratio} | {med(group, 'cpu_pct'):.0f} | {med(group, 'cycles_per_req'):,.0f} | {sum(r['errors'] + r['connect_failures'] for r in group)} |")
    lines += ["", "## 부하 상태의 지연 (개방형 루프)", "",
              "요청을 정해진 속도로 보내고, 보내기로 한 시각부터 응답까지를 잽니다. 속도는 net(epoll)의 최대 처리량의 50%와 80%이며 모든 서버에 같은 값을 씁니다.", "",
              "| 워크로드 | 부하 (req/s) | 서버 | p50 (µs) | p99 (µs) | p99.9 (µs) | 서버 CPU (%) | 못 보낸 요청 |", "|---|---|---|---|---|---|---|---|"]
    for cell in c["cells"]:
        for name, percent, rate in zip(("r50", "r80"), ("50%", "80%"), data["rates"][cell]):
            for server in servers(parse(cell)[0]):
                group = runs[cell, server, name]
                tail = spread([r["p999_ns"] / 1000 for r in group]) if min(r["samples"] for r in group) >= 100_000 else "—"
                lines.append(f"| {title(cell)} | {percent}: {rate:,} | {NAMES[server]} | {spread([r['p50_ns'] / 1000 for r in group], 1)} | {spread([r['p99_ns'] / 1000 for r in group], 1)} | {tail} | {med(group, 'cpu_pct'):.0f} | {max(r['unsent'] for r in group):,} |")
    lines += ["", "## 메모리와 유휴 CPU", "", "연결마다 요청 하나를 주고받은 뒤 그대로 둔 상태입니다. 커널의 소켓 버퍼는 RSS에 들어가지 않습니다.", "",
              "| 종류 | 서버 | 연결 | 총 RSS (MiB) | 연결당 (KiB) | 유휴 CPU (%) |", "|---|---|---|---|---|---|"]
    for key, r in data["memory"].items():
        mode, server, conns = key.split("|")
        each = f"{(r['rss_kib'] - r['rss_empty_kib']) / int(conns):.2f}" if int(conns) > 1 else "—"
        lines.append(f"| {mode} | {NAMES[server]} | {int(conns):,} | {r['rss_kib'] / 1024:.1f} | {each} | {r['idle_cpu_pct']:.1f} |")
    lines += ["", "## 요청당 시스템 콜", "", "`strace -f -c`로 3초 동안 닫힌 루프 부하를 주고 전체 호출 수를 요청 수로 나눴습니다. strace가 서버를 느리게 해서 한 번에 모이는 이벤트 수가 평소와 다를 수 있습니다.", "",
              "| 종류 | 서버 | 연결 | 요청당 합계 | 내역 |", "|---|---|---|---|---|"]
    for key, r in data["syscalls"].items():
        mode, server, conns = key.split("|")
        calls = {k: v for k, v in r["calls"].items() if k != "total"}
        top = ", ".join(f"{k} {v / r['requests']:.2f}" for k, v in sorted(calls.items(), key=lambda kv: -kv[1])[:4] if v / r["requests"] >= 0.005)
        lines.append(f"| {mode} | {NAMES[server]} | {int(conns):,} | {sum(calls.values()) / r['requests']:.2f} | {top} |")
    lines += ["", "## 루프 계측 (`IEUM_NET_TRACE` 빌드, epoll)", "", "닫힌 루프 최대 부하입니다. 시간은 `clock_gettime` 한 번의 비용(마지막 열)을 뺀 평균입니다. 재개 시간은 `co_await`가 다시 걸리기 전까지이고, 그 안의 `send` 등이 포함됩니다.", "",
              "| 워크로드 | 요청당 할당 | epoll_wait 한 번의 이벤트 (평균) | 1개만 온 비율 | 해시 조회 (ns) | 재개 1회 (ns) | 시계 (ns) |", "|---|---|---|---|---|---|---|"]
    for key, r in data["trace"].items():
        mode, conns = key.split("|")
        t = r["trace"]
        mean = lambda h: max(h["sum"] / h["count"] - t["clock_ns"], 0) if h["count"] else 0
        batch = t["batch"]
        lines.append(f"| {mode}, 연결 {int(conns):,} | {r['allocs_per_req']:.2f} | {batch['sum'] / batch['count']:.1f} | {100 * batch['bucket'][1] / batch['count']:.0f}% | {mean(t['lookup']):.0f} | {mean(t['resume']):,.0f} | {t['clock_ns']} |")
    lines += ["", "## 코어 2개 (스레드 2, 연결 256)", "", "스케일링 효율은 2코어 처리량 ÷ (1코어 처리량 × 2)입니다. 부하 생성기가 CPU 3개뿐이어서 2코어까지만 쟀습니다.", "",
              "| 종류 | 서버 | 1코어 (req/s) | 2코어 (req/s) | 효율 |", "|---|---|---|---|---|"]
    for mode in ("echo", "plain"):
        for server in ("epoll", "uring"):
            one, two = ([v["rps"] for k, v in data["scaling"].items() if k.startswith(f"{mode}|{server}|{n}|")] for n in (1, 2))
            lines.append(f"| {mode} | {NAMES[server]} | {spread(one)} | {spread(two)} | {100 * statistics.median(two) / (2 * statistics.median(one)):.0f}% |")
    lines += ["", "## 연결 20,000개 (TCP echo 64 B, 1회)", "", "| 서버 | 처리량 (req/s) | p99 (ms) | 연결 실패 | 오류 | 부하 중 RSS (MiB) |", "|---|---|---|---|---|---|"]
    for key, r in data["limit"].items():
        lines.append(f"| {NAMES[key.split('|')[0]]} | {r['rps']:,.0f} | {r['p99_ns'] / 1e6:.0f} | {r['connect_failures']} | {r['errors']} | {r['rss_kib'] / 1024:.1f} |")
    lines += ["", "## 재현", "", "```sh", "python3 libs/net/bench/perf/run.py <작업 폴더>        # perf, strace 필요", "```", ""]
    panels = []
    for cell in c["cells"]:
        if parse(cell)[0] != "file": panels.append((title(cell), [(NAMES[s], med(runs[cell, s, "max"], "rps") / 1000) for s in servers(parse(cell)[0])]))
    svg = [chart("최대 처리량", panels[i:i + 3], "천 req/s") for i in range(0, len(panels), 3)]
    return "\n".join(lines), stack(svg)


def stack(svgs):
    """One SVG with the given ones below each other."""
    sizes = [tuple(map(int, re.search(r'width="(\d+)" height="(\d+)"', s).groups())) for s in svgs]
    body, y = [], 0
    for svg, (_, height) in zip(svgs, sizes):
        body.append(svg.replace("<svg ", f'<svg y="{y}" ', 1))
        y += height
    width = max(w for w, _ in sizes)
    return f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{y}" viewBox="0 0 {width} {y}">\n' + "".join(body) + "</svg>\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("work", type=Path, help="folder for the builds")
    parser.add_argument("--name", default="perf-baseline", help="report name under docs/benchmarks")
    parser.add_argument("--reps", type=int, default=5)
    parser.add_argument("--full", action="store_true", help="every workload combination")
    parser.add_argument("--cells", help="comma-separated workloads instead of the core set, such as echo-64-64,plain-64")
    parser.add_argument("--docs", type=Path, default=DOCS, help="where the report goes")
    parser.add_argument("--resume", type=Path, help="raw JSON to continue or to report again")
    parser.add_argument("--rates", type=Path, help="raw JSON whose open-loop rates to reuse, for a before/after comparison")
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    build(args.work.resolve())
    now = datetime.datetime.now().astimezone()
    for folder in ("raw", "charts"): (args.docs / folder).mkdir(parents=True, exist_ok=True)
    raw = args.resume or args.docs / "raw" / f"perf-{now:%Y%m%d-%H%M%S}.json"
    data = json.loads(raw.read_text()) if args.resume else {"date": now.isoformat(timespec="seconds"), "raw": raw.name, "environment": environment(),
                                                             "config": {"cells": args.cells.split(",") if args.cells else FULL if args.full else CORE, "reps": args.reps}}
    if args.rates: data["rates"] = json.loads(args.rates.read_text())["rates"]
    args.reps = data["config"]["reps"]
    ctx = argparse.Namespace(work=args.work.resolve(), args=args, data=data, raw=raw)
    collect(ctx)
    text, svg = report(data)
    (args.docs / f"{args.name}.md").write_text(text)
    (args.docs / "charts" / "perf-throughput.svg").write_text(svg)
    print("wrote", args.docs / f"{args.name}.md")


if __name__ == "__main__": main()
