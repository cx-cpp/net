#!/usr/bin/env python3
"""Tail latency of HTTP servers at fixed request rates, one server CPU. tail.py <work dir>"""
import datetime, json, os, statistics, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from run import HTTP, build, chart, free_port  # noqa: E402

SERVER_CPU, LOAD_CPUS = "1", "3-5"
RATES, CONNS, REPEATS, DURATION = (1_000, 10_000, 50_000), 64, 5, 10
SPIN = "net busy poll"
KEYS = ("p50_ns", "p99_ns", "p999_ns", "max_ns")


def measure(work, name, rate):
    port = free_port()
    env = dict(os.environ, GOMAXPROCS="1")
    if name == SPIN: env.update(IEUM_NET_SPIN_US="2000", IEUM_NET_CPU=SERVER_CPU)
    binary = work / HTTP["net" if name == SPIN else name]
    server = subprocess.Popen(["taskset", "-c", SERVER_CPU, str(binary), str(port)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(0.3)
        out = subprocess.run(["taskset", "-c", LOAD_CPUS, str(work / "load"), "--proto", "http", "--port", str(port), "--conns", str(CONNS), "--rate", str(rate),
                              "--warmup", "2", "--duration", str(DURATION)], capture_output=True, text=True, check=True, timeout=120).stdout
        return json.loads(out.strip().splitlines()[-1])
    finally:
        server.kill()
        server.wait()


def main():
    work = Path(sys.argv[1]).resolve()
    build(work)
    subprocess.run(["g++", "-std=c++20", "-O2", str(HERE / "load.cpp"), "-o", str(work / "load"), "-lpthread"], check=True)
    names, runs = [SPIN, *HTTP], []
    for turn in range(REPEATS):
        for rate in RATES:
            for name in names[turn % len(names):] + names[:turn % len(names)]:  # the order rotates
                runs.append(dict(measure(work, name, rate), server=name, rate=rate, turn=turn))
                print(datetime.datetime.now().strftime("%T"), turn, rate, name, {k: runs[-1][k] // 1000 for k in KEYS}, flush=True)

    date = datetime.date.today().strftime("%Y%m%d")
    docs = HERE.parents[1] / "docs" / "benchmarks"
    (docs / "raw" / f"tail-{date}.json").write_text(json.dumps(runs, indent=1))
    lines = [f"# 꼬리 지연 ({datetime.date.today()})", "",
             "`bench/perf/tail.py`가 생성합니다. **가상 머신 한 대의 loopback에서 잰 값이며 실제 네트워크의 지연이 아닙니다.**", "",
             f"- HTTP `GET /`, 연결 {CONNS}개, 서버 스레드 1개(vCPU {SERVER_CPU}), 부하 생성기 vCPU {LOAD_CPUS}",
             f"- 정해진 속도로 요청을 보내는 open loop입니다. 지연은 보내려던 시각부터 잽니다. 준비 2초, 측정 {DURATION}초, {REPEATS}회",
             f"- `{SPIN}`: `busy_poll(2000us)`와 `pin_thread`를 켠 net",
             "- 값은 회차의 중앙값(µs)이고, 괄호는 p99.9의 최소–최대입니다.", ""]
    for rate in RATES:
        lines += [f"## 초당 {rate:,}건", "", "| 서버 | p50 | p99 | p99.9 | 최대 | 오류·미전송 |", "|---|---|---|---|---|---|"]
        rows = []
        for name in names:
            got = [r for r in runs if r["server"] == name and r["rate"] == rate]
            mid = {k: statistics.median(r[k] for r in got) / 1000 for k in KEYS}
            tail = [r["p999_ns"] / 1000 for r in got]
            rows.append((name, mid))
            lines.append(f"| {name} | {mid['p50_ns']:,.0f} | {mid['p99_ns']:,.0f} | {mid['p999_ns']:,.0f} ({min(tail):,.0f}–{max(tail):,.0f}) | {mid['max_ns']:,.0f} | {sum(r['errors'] + r['unsent'] for r in got)} |")
        lines += ["", f"![p99.9, 초당 {rate:,}건](charts/tail-{rate}.svg)", ""]
        panels = [(heading, sorted(((n, m[key]) for n, m in rows), key=lambda row: row[1])) for heading, key in (("p50", "p50_ns"), ("p99.9", "p999_ns"))]
        (docs / "charts" / f"tail-{rate}.svg").write_text(chart(f"지연, 초당 {rate:,}건", panels, "µs").replace('fill="#b4b2aa"><title>net', 'fill="#2a78d6"><title>net'))
    (docs / "tail.md").write_text("\n".join(lines))


if __name__ == "__main__":
    main()
