#!/usr/bin/env python3
"""Primary-crash benchmark for a local PennCloud cluster.

Starts a fresh cluster and runs build/failover_bench (one client thread per
row, put then get in a loop) while killing one worker per trial with SIGKILL
and restarting it 20 s later. Reports how long the coordinator took to drop
the dead worker, how long writes to the rows it led were stalled, read and
write latency on the other rows, failed requests and stale reads.

    make bench                                # build, then run 6 trials
    python3 tests/failover_bench.py --trials 3

Exits non-zero if a request failed, a read returned an older value than the
write before it, or a row's writes never came back.
"""

import argparse
import csv
import http.client
import json
import os
import statistics
import subprocess
import sys
import time
import urllib.parse

sys.dont_write_bytecode = True
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))
import e2e_test as E  # noqa: E402

BENCH = os.path.join(ROOT, "build", "failover_bench")
PAUSE_MS = 10
WARMUP_S = 8
DOWN_S = 20
AFTER_S = 25


def now_ms():
    return int(time.time() * 1000)


def replicas(row):
    conn = http.client.HTTPConnection(*E.COORDINATOR, timeout=2)
    conn.request("GET", "/getreplicas?row=" + urllib.parse.quote(row))
    body = conn.getresponse().read().decode()
    conn.close()
    return [l.strip() for l in body.splitlines() if l.strip()]


def status(port):
    try:
        return E.worker_status(port)
    except Exception:
        return None


def poll(pred, timeout_s, interval=0.05):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            if pred():
                return now_ms()
        except Exception:
            pass
        time.sleep(interval)
    return None


def pct(xs, p):
    xs = sorted(xs)
    return xs[min(len(xs) - 1, int(round(p / 100 * (len(xs) - 1))))] if xs else None


def analyze(path, t_kill, t_restart, led):
    ops = []
    with open(path) as f:
        for r in csv.DictReader(f):
            ops.append((r["op"], r["row"], int(r["start_ms"]), int(r["end_ms"]), int(r["status"])))
    down = lambda s: t_kill <= s < t_restart  # noqa: E731
    res = {
        "put_p50_ms": statistics.median(e - s for op, _, s, e, st in ops if op == "put" and st == 1 and e < t_kill),
        "led_rows": len(led),
        "write_outage_ms": [],
    }
    for row in led:
        # Longest gap between two successful writes to the row around the crash
        done = sorted(e for op, r, s, e, st in ops if op == "put" and r == row and st == 1)
        gaps = [b - a for a, b in zip(done, done[1:]) if b > t_kill and a < t_restart]
        res["write_outage_ms"].append(max(gaps) if gaps and done[-1] > t_kill else None)
    res["put_max_ms_other_rows"] = max(
        (e - s for op, r, s, e, st in ops if op == "put" and r not in led and down(s)), default=None)
    res["get_max_ms_led_rows"] = max(
        (e - s for op, r, s, e, st in ops if op == "get" and r in led and down(s)), default=None)
    res["put_max_ms_after_restart"] = max(
        (e - s for op, _, s, e, st in ops if op == "put" and t_restart <= s < t_restart + 15000), default=None)
    res["failed"] = sum(1 for *_, st in ops if st == 0)
    res["stale_reads"] = sum(1 for *_, st in ops if st == 2)
    res["ops"] = len(ops)
    return res


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--trials", type=int, default=6, help="crash trials, cycling over the workers")
    parser.add_argument("--rows", type=int, default=48, help="rows, one client thread each")
    parser.add_argument("--out", default=os.path.join(ROOT, "logs", "failover_bench"))
    args = parser.parse_args()
    if not os.path.exists(BENCH):
        sys.exit("build/failover_bench is missing; run `make bench`")
    os.makedirs(args.out, exist_ok=True)
    os.chdir(ROOT)

    if not E.start_cluster(clean=True):
        sys.exit("cluster did not start")
    rows = [f"bench:{i}" for i in range(args.rows)]
    workers = sorted(E.WORKERS)
    results = []
    try:
        for i in range(args.trials):
            w = workers[i % len(workers)]
            path = os.path.join(args.out, f"trial{i}.csv")
            bench = subprocess.Popen([BENCH, E.COORDINATOR[0], str(E.COORDINATOR[1]), str(args.rows),
                                      str(WARMUP_S + DOWN_S + AFTER_S), str(PAUSE_MS), path])
            time.sleep(WARMUP_S)

            addr = f"127.0.0.1:{E.WORKERS[w]}"
            led = [r for r in rows if replicas(r)[0] == addr]
            peer = next(n for n in workers if n != w)

            t_kill = now_ms()
            E.kill_worker(w)
            t_drop = poll(lambda: addr not in replicas(led[0]), DOWN_S)
            time.sleep(max(0, (t_kill + DOWN_S * 1000 - now_ms()) / 1000))

            t_restart = now_ms()
            E.start_worker(w)
            t_synced = poll(lambda: (lambda s: s and s["in_ring"] and s["synced"])(status(E.WORKERS[w])), 60, 0.1)
            poll(lambda: status(E.WORKERS[peer])["members"] == len(workers), 60, 0.1)
            bench.wait()

            r = analyze(path, t_kill, t_restart, led)
            r.update(trial=i, killed=w,
                     coordinator_drop_ms=t_drop and t_drop - t_kill,
                     rejoin_synced_ms=t_synced and t_synced - t_restart)
            results.append(r)
            print(json.dumps(r), flush=True)
            time.sleep(3)
    finally:
        subprocess.run(["bash", "kill_all.sh"], cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    with open(os.path.join(args.out, "summary.json"), "w") as f:
        json.dump(results, f, indent=1)

    outages = [o for r in results for o in r["write_outage_ms"] if o is not None]
    never = sum(1 for r in results for o in r["write_outage_ms"] if o is None)
    failed = sum(r["failed"] for r in results)
    stale = sum(r["stale_reads"] for r in results)
    print(f"\n== {len(results)} trials, {sum(r['ops'] for r in results)} requests")
    print("coordinator drops the dead worker after (ms):", [r["coordinator_drop_ms"] for r in results])
    if outages:
        print(f"writes to the rows it led stall for (ms): n={len(outages)} min={min(outages)} "
              f"p50={pct(outages, 50)} p90={pct(outages, 90)} max={max(outages)}")
    print("slowest get on those rows while it is down (ms):", [r["get_max_ms_led_rows"] for r in results])
    print("slowest put on other rows while it is down (ms):", [r["put_max_ms_other_rows"] for r in results])
    print("slowest put in the 15 s after it restarts (ms):", [r["put_max_ms_after_restart"] for r in results])
    print("restarted worker synced after (ms):", [r["rejoin_synced_ms"] for r in results])
    print("put p50 before the crash (ms):", [r["put_p50_ms"] for r in results])
    print(f"failed requests: {failed}, stale reads: {stale}, rows whose writes never resumed: {never}")
    sys.exit(1 if failed or stale or never else 0)


if __name__ == "__main__":
    main()
