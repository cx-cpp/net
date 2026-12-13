#!/usr/bin/env python3
"""Runs h2spec (HTTP/2, plain and TLS) and the Autobahn Testsuite (WebSocket) against itda_conformance_server.

usage: run.py <server binary> <h2spec binary>     (needs openssl and docker; ports 9500 and 9501)
Exits 1 when a case fails that is not listed in EXPECTED.
"""
import collections, json, os, shutil, socket, subprocess, sys, tempfile, time, traceback
import xml.etree.ElementTree as ET

# itda answers an invalid preface on the plain port as a bad HTTP/1.1 request, so h2spec gets no GOAWAY there.
EXPECTED = {"h2spec plain": {"http2/3.5: Sends invalid connection preface"}}
PASSING = {"OK", "NON-STRICT", "INFORMATIONAL", "UNIMPLEMENTED"}
IMAGE = "crossbario/autobahn-testsuite"


def h2spec(binary, work, name, port, tls):
    report = os.path.join(work, f"{port}.xml")
    subprocess.run([binary, "-h", "127.0.0.1", "-p", str(port), "-o", "5", "-j", report] + (["-t", "-k"] if tls else []))
    cases = list(ET.parse(report).getroot().iter("testcase"))
    failed = [f'{c.get("package")}: {c.get("classname")}' for c in cases if c.find("failure") is not None or c.find("error") is not None]
    return name, len(cases), failed, ""


# One container per group: a single run of every case is killed (exit 137) in the compression cases.
GROUPS = ["1 2 3 4 5 6 7 10", "9", "12.1 12.2", "12.3 12.4", "12.5", "13.1 13.2", "13.3 13.4", "13.5 13.6", "13.7"]


def autobahn(work):
    cases, broken = {}, []
    for number, group in enumerate(GROUPS):
        spec = {"outdir": f"/work/reports{number}", "servers": [{"agent": "itda", "url": "ws://127.0.0.1:9500/echo"}],
                "cases": [f"{g}.*" for g in group.split()]}
        with open(os.path.join(work, "spec.json"), "w") as out:
            json.dump(spec, out)
        code = subprocess.run(["docker", "run", "--rm", "--network", "host", "-v", f"{work}:/work", IMAGE,
                               "wstest", "-m", "fuzzingclient", "-s", "/work/spec.json"], stdout=subprocess.DEVNULL).returncode
        if code:
            broken.append(f"cases {group}: wstest exited with {code}")
            continue
        with open(os.path.join(work, f"reports{number}", "index.json")) as report:
            cases.update(json.load(report)["itda"])
    failed = [f'{case}: {r["behavior"]}, close {r["behaviorClose"]}' for case, r in cases.items()
              if r["behavior"] not in PASSING or r["behaviorClose"] not in PASSING]
    counts = collections.Counter(r["behavior"] for r in cases.values())
    return "Autobahn", len(cases), failed + broken, ", ".join(f"{k} {v}" for k, v in sorted(counts.items()))


def report(result):
    """Prints one result as GitHub annotations, and tells whether it is bad."""
    name, total, failed, note = result
    unexpected = [f for f in failed if f not in EXPECTED.get(name, set())]
    print(f"\n::notice::{name}: {total} cases, {len(unexpected)} unexpected failures" + (f" ({note})" if note else ""))
    if unexpected:
        print(f"::error::{name}%0A" + "%0A".join(unexpected[:100]))
    return bool(unexpected) or total == 0


def peak_memory(pid):
    with open(f"/proc/{pid}/status") as status:
        return next((line.split(":", 1)[1].strip() for line in status if line.startswith("VmHWM")), "unknown")


def main():
    server, tool = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    work = tempfile.mkdtemp()
    try:
        cert, key = os.path.join(work, "cert.pem"), os.path.join(work, "key.pem")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", cert, "-days", "1",
                        "-subj", "/CN=localhost"], check=True, capture_output=True)
        process = subprocess.Popen([server, cert, key])
        try:
            for _ in range(100):
                try:
                    socket.create_connection(("127.0.0.1", 9501), 1).close()
                    break
                except OSError:
                    time.sleep(0.1)
            bad = report(h2spec(tool, work, "h2spec plain", 9500, False))
            bad = report(h2spec(tool, work, "h2spec TLS", 9501, True)) or bad
            bad = report(autobahn(work)) or bad
            if process.poll() is None:
                print(f"::notice::server peak memory: {peak_memory(process.pid)}")
            else:
                print(f"::error::the server exited during the run with {process.returncode}")
                bad = True
        finally:
            process.kill()
    finally:
        shutil.rmtree(work, ignore_errors=True)  # docker leaves files of root that stay
    return 1 if bad else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception:  # as an annotation, readable without the log
        print("\n::error::" + traceback.format_exc()[-3000:].replace("\n", "%0A"))
        raise
