"""Run NovaMonitor in an isolated directory and record Linux process and write statistics."""
import argparse
import csv
import os
from pathlib import Path
import re
import sqlite3
import subprocess
import time


def monitor(binary, directory, seconds):
    directory.mkdir(parents=True, exist_ok=False)
    config = directory / "monitor.toml"
    config.write_text('[logging]\nlevel = "debug"\n')
    log = directory / "monitor.log"
    db = directory / "novamonitor.db"
    env = {k: v for k, v in os.environ.items() if not k.startswith("NOVAMONITOR_")}
    with log.open("w") as output, log.open() as reader, (directory / "resources.csv").open("w") as data:
        rows = csv.writer(data)
        rows.writerow(["elapsed_s", "cpu_s", "rss_kib", "threads", "fds", "db_bytes", "wal_bytes",
                       "commits", "mean_latency_us", "max_latency_us"])
        command = [binary, "--config", config.name]
        start = time.monotonic()
        process = subprocess.Popen(command, cwd=directory, env=env, stdout=output, stderr=subprocess.STDOUT)
        proc = Path("/proc") / str(process.pid)
        try:
            while True:
                remaining = start + seconds - time.monotonic()
                if remaining <= 0:
                    break
                time.sleep(min(60, remaining))
                if process.poll() is not None:
                    raise RuntimeError(f"unexpected exit, see {log}")
                status = (proc / "status").read_text()
                rss = re.search(r"VmRSS:\s+(\d+)", status)[1]
                threads = re.search(r"Threads:\s+(\d+)", status)[1]
                ticks = sum(map(int, (proc / "stat").read_text().split()[13:15]))
                latencies = [int(x) for x in re.findall(r"latency_us=(\d+)", reader.read())]
                wal = db.with_name(db.name + "-wal")
                rows.writerow([round(time.monotonic() - start, 2), ticks / os.sysconf("SC_CLK_TCK"),
                               rss, threads, len(list((proc / "fd").iterdir())), db.stat().st_size,
                               wal.stat().st_size if wal.exists() else 0, len(latencies),
                               sum(latencies) // len(latencies) if latencies else "", max(latencies, default="")])
                data.flush()
                if remaining >= 60 and not latencies:
                    raise RuntimeError(f"no commits for a minute, see {log}")
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
                raise
    summary = log.read_text().splitlines()[-1]
    counts = {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", summary)}
    with sqlite3.connect(db) as connection:
        saved = connection.execute("SELECT COUNT(*) FROM samples").fetchone()[0]
        integrity = connection.execute("PRAGMA integrity_check").fetchone()[0]
    print(summary, "rows=", saved, "integrity=", integrity)
    if (process.returncode or integrity != "ok" or not saved or
            saved != counts["committed"] - counts["deleted"] or
            any(counts[key] for key in ("collection_failed", "rejected", "write_failed", "dropped",
                                        "callback_failed", "cleanup_failed"))):
        raise SystemExit(f"soak failed, see {directory}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("output", type=Path, help="new directory for this run")
    parser.add_argument("--seconds", type=int, default=72 * 3600)
    args = parser.parse_args()
    if args.seconds < 1:
        parser.error("--seconds must be positive")
    monitor(args.binary.resolve(), args.output.resolve(), args.seconds)
