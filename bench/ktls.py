#!/usr/bin/env python3
"""File serving over HTTPS with and without kTLS (and plain HTTP for reference). usage: ktls.py [library build dir]

The server runs on one core and wrk on others. Needs wrk, openssl and the kernel tls module (sudo modprobe tls).
"""
import datetime, json, os, re, socket, statistics, subprocess, sys, tempfile, time
from pathlib import Path

BENCH = Path(__file__).resolve().parent
ITDA = BENCH.parent
BUILD = Path(sys.argv[1] if len(sys.argv) > 1 else ITDA.parent.parent / "build").resolve()
SIZES = {"16 KiB": 16 << 10, "64 KiB": 64 << 10, "1 MiB": 1 << 20, "10 MiB": 10 << 20}
MODES = ("https", "ktls", "http")
CONNECTIONS, WARMUP, SECONDS, ROUNDS = 32, 2, 8, 3


def cpu_seconds(pid):
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")


def kernel_connections():
    return sum(int(l.split()[1]) for l in Path("/proc/net/tls_stat").read_text().splitlines() if l.startswith("TlsTxSw"))


def wrk(url, seconds):
    script = "done = function(s) local e = s.errors io.write(string.format('RESULT %d %d %d %d\\n', s.requests, s.bytes, s.duration, e.connect + e.read + e.write + e.status + e.timeout)) end"
    Path("report.lua").write_text(script)
    out = subprocess.run(["taskset", "-c", "1-4", "wrk", "-t4", f"-c{CONNECTIONS}", f"-d{seconds}s", "-s", "report.lua", url], check=True, capture_output=True, text=True).stdout
    return [int(v) for v in re.search(r"^RESULT (\d+) (\d+) (\d+) (\d+)", out, re.M).groups()]


def measure(server_binary, mode, size_name):
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    server = subprocess.Popen(["taskset", "-c", "0", server_binary, str(port), "files", mode, "cert.pem", "key.pem"], stderr=subprocess.DEVNULL)
    try:
        time.sleep(0.3)
        url = f"{'http' if mode == 'http' else 'https'}://127.0.0.1:{port}/{SIZES[size_name]}.bin"
        in_kernel = kernel_connections()
        wrk(url, WARMUP)
        if mode == "ktls" and kernel_connections() == in_kernel: raise RuntimeError("the kernel did not encrypt: kTLS is not in effect")
        before = cpu_seconds(server.pid)
        requests, received, microseconds, errors = wrk(url, SECONDS)
        cpu = cpu_seconds(server.pid) - before
        if server.poll() is not None: raise RuntimeError("the server exited")
        return {"mode": mode, "size": size_name, "mib_per_s": received / (microseconds / 1e6) / (1 << 20), "cpu_s_per_gib": cpu / (received / (1 << 30)),
                "server_cpu_pct": 100 * cpu / (microseconds / 1e6), "errors": errors}
    finally:
        server.kill()
        server.wait()


def main():
    work = tempfile.mkdtemp(prefix="itda-ktls-", dir=BUILD)
    server = f"{work}/ktls_server"
    subprocess.run(["g++", "-std=c++20", "-O3", "-DNDEBUG", f"-I{ITDA / 'include'}", f"-I{ITDA.parent.parent / 'include'}", str(BENCH / "ktls/server.cpp"),
                    str(BUILD / "libs/itda/libieum_itda_tls.a"), str(BUILD / "libs/itda/libieum_itda.a"), "-lssl", "-lcrypto", "-pthread", "-o", server], check=True)
    os.chdir(work)
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "key.pem", "-out", "cert.pem", "-days", "2", "-subj", "/CN=localhost"], check=True, capture_output=True)
    os.mkdir("files")
    for size in SIZES.values(): Path(f"files/{size}.bin").write_bytes(os.urandom(size))
    runs = []
    for round_ in range(ROUNDS):
        for size_name in SIZES:
            for mode in MODES:
                runs.append(measure(server, mode, size_name))
                print(json.dumps(runs[-1]), flush=True)
    result = {"date": datetime.date.today().isoformat(), "kernel": os.uname().release, "openssl": subprocess.run(["openssl", "version"], capture_output=True, text=True).stdout.strip(),
              "commit": subprocess.run(["git", "-C", str(ITDA), "rev-parse", "--short", "HEAD"], capture_output=True, text=True).stdout.strip(),
              "connections": CONNECTIONS, "seconds": SECONDS, "rounds": ROUNDS, "runs": runs}
    out = ITDA / "docs/benchmarks/raw" / f"ktls-{datetime.datetime.now():%Y%m%d-%H%M%S}.json"
    out.write_text(json.dumps(result, indent=1) + "\n")
    print(f"\n{'size':8} " + " ".join(f"{m + ' MiB/s':>12} {m + ' cpu s/GiB':>16}" for m in MODES))
    for size_name in SIZES:
        cells = []
        for mode in MODES:
            these = [r for r in runs if r["size"] == size_name and r["mode"] == mode]
            cells.append(f"{statistics.median(r['mib_per_s'] for r in these):12.0f} {statistics.median(r['cpu_s_per_gib'] for r in these):16.3f}")
        print(f"{size_name:8} " + " ".join(cells))
    print(f"errors: {sum(r['errors'] for r in runs)}\n{out}")


main()
