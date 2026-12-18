"""Exercise the installed application through its CLI, signals and SQLite file."""
import os
from pathlib import Path
import re
import signal
import sqlite3
import subprocess
import sys
import tempfile
import time

binary = str(Path(sys.argv[1]).resolve())
environment = {key: value for key, value in os.environ.items() if not key.startswith("NOVAMONITOR_")}

def wait_for(predicate, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.05)
    raise AssertionError("condition timed out")

with tempfile.TemporaryDirectory(prefix="novamonitor-test-") as directory:
    root = Path(directory)
    config = root / "monitor.toml"
    database = root / "metrics.db"

    def configure(interval=100, storage=database, days=7):
        temporary = config.with_suffix(".tmp")
        temporary.write_text(f'[sampling]\ninterval_ms = {interval}\n[storage]\npath = "{storage}"\n'
                             f'retention_days = {days}\n')
        temporary.replace(config)

    def invoke(*arguments, success=True):
        result = subprocess.run([binary, *arguments], cwd=root, env=environment,
                                text=True, capture_output=True, timeout=12)
        assert (result.returncode == 0) == success, result.stdout + result.stderr
        return result.stdout + result.stderr

    def rows():
        if not database.exists():
            return 0
        try:
            with sqlite3.connect(database, timeout=0.1) as connection:
                return connection.execute("SELECT count(*) FROM samples").fetchone()[0]
        except sqlite3.OperationalError:
            return 0

    assert "Usage" in invoke("--help")
    invoke("--unknown", success=False)
    invoke("--config", success=False)
    invoke("--config", "", success=False)
    invoke("--set", "invalid", success=False)
    invoke("--set", "storage.path=:memory:", "--check-config", success=False)
    invoke("--set", "unknown.key=1", "--check-config", success=False)
    invoke("--once", "--check-config", success=False)
    environment["NOVAMONITOR_SAMPLING__INTERVAL_MS"] = "235"
    assert '"interval_ms":235' in invoke("--check-config")
    assert '"interval_ms":450' in invoke("--check-config", "--set", "sampling.interval_ms=450")
    del environment["NOVAMONITOR_SAMPLING__INTERVAL_MS"]
    invoke("--config", "missing.toml", success=False)
    configure()
    assert "configuration valid" in invoke("--config", str(config), "--check-config")
    assert not database.exists(), "validation must not create storage"
    invoke("--config", str(config), "--once")
    assert rows() == 1
    with sqlite3.connect(database) as connection:
        connection.execute("INSERT INTO samples(timestamp_ms,load1,load5,load15,memory_total_bytes,"
                           "memory_available_bytes) VALUES(0,0,0,0,1,1)")
    invoke("--config", str(config), "--once")
    assert rows() == 2, "retention must remove expired rows"
    with sqlite3.connect(database) as connection:
        connection.execute("CREATE TRIGGER forbid_cleanup BEFORE DELETE ON samples "
                           "BEGIN SELECT RAISE(ABORT, 'cleanup blocked'); END")
        connection.execute("UPDATE samples SET timestamp_ms=0")
    report = invoke("--config", str(config), "--once")
    assert "committed=1 write_failed=0" in report and "cleanup_failed=1" in report, report
    with sqlite3.connect(database) as connection:
        connection.execute("DROP TRIGGER forbid_cleanup")
    invoke("--config", str(config), "--once")
    assert rows() == 2
    with sqlite3.connect(database) as connection:
        connection.execute("CREATE TRIGGER ignore_sample BEFORE INSERT ON samples "
                           "BEGIN SELECT RAISE(IGNORE); END")
        report = invoke("--config", str(config), "--once", success=False)
        assert "committed=0 write_failed=1" in report and rows() == 2, report
        connection.execute("DROP TRIGGER ignore_sample")
    configure(interval=0)
    invoke("--config", str(config), "--check-config", success=False)
    configure()
    log = root / "run.log"
    with log.open("w") as output:
        process = subprocess.Popen([binary, "--config", str(config), "--set", "executor.capacity=1"], cwd=root, env=environment,
                                   stdout=output, stderr=subprocess.STDOUT, text=True)
        try:
            wait_for(lambda: rows() >= 4)
            configure(interval=200, storage=root / "restart.db")
            wait_for(lambda: "configuration applied interval_ms=200" in log.read_text())
            assert "require restart" in log.read_text()
            assert not (root / "restart.db").exists()
            configure(interval=0)
            wait_for(lambda: "configuration reload failed" in log.read_text())
            count = rows()
            wait_for(lambda: rows() > count)
            configure(interval=100)
            wait_for(lambda: "configuration applied interval_ms=100" in log.read_text())
            # Hold an external SQLite writer. The service must diagnose loss, then recover.
            with sqlite3.connect(database, timeout=1) as blocker:
                blocker.execute("BEGIN IMMEDIATE")
                wait_for(lambda: "write failed, sample lost" in log.read_text())
                wait_for(lambda: "state=degraded" in log.read_text())
                wait_for(lambda: "sample rejected: queue full" in log.read_text())
                blocker.rollback()
            count = rows()
            wait_for(lambda: rows() > count)
            wait_for(lambda: "state=running" in log.read_text())
            with sqlite3.connect(database, timeout=1) as blocker:
                blocker.execute("BEGIN IMMEDIATE")
                before = log.read_text().count("sample rejected")
                wait_for(lambda: log.read_text().count("sample rejected") > before)
                started = time.monotonic()
                process.send_signal(signal.SIGTERM)
                assert process.wait(timeout=10) == 0, log.read_text()
                blocker.rollback()
            assert time.monotonic() - started < 10
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    text = log.read_text()
    summary = dict((key, int(value)) for key, value in re.findall(r"(\w+)=(\d+)", text.split("summary ")[-1]))
    assert summary["accepted"] == summary["committed"] + summary["write_failed"] + summary["dropped"], text
    assert summary["collected"] == summary["accepted"] + summary["rejected"], text
    assert summary["rejected"] > 0 and summary["dropped"] == 0, text
    assert summary["write_failed"] > 0 and summary["callback_failed"] == 0, text
    assert rows() == 2 + summary["committed"] - summary["deleted"], text
    invoke("--config", str(config), "--once")
    assert rows() >= 3
    # Force startup to wait on CREATE INDEX while replacing the configuration.
    configure(interval=60000)
    with sqlite3.connect(database) as blocker, log.open("w") as output:
        blocker.execute("DROP INDEX samples_timestamp")
        blocker.execute("BEGIN IMMEDIATE")
        process = subprocess.Popen([binary, "--config", str(config)], cwd=root, env=environment,
                                   stdout=output, stderr=subprocess.STDOUT)
        try:
            descriptors = Path(f"/proc/{process.pid}/fd")
            wait_for(lambda: any(fd.resolve() == database for fd in descriptors.iterdir()))
            configure()
            blocker.rollback()
            wait_for(lambda: "configuration applied interval_ms=100" in log.read_text())
            count = rows()
            wait_for(lambda: rows() >= count + 2)

            # Extend retention while writes queued under a shorter policy are blocked.
            blocker.execute("BEGIN IMMEDIATE")
            old = int(time.time() * 1000) - 2 * 86400000
            blocker.execute("INSERT INTO samples VALUES(NULL,?,0,0,0,1,1)", (old,))
            configure(days=1)
            applied = "configuration applied interval_ms=100 retention_days="
            wait_for(lambda: applied + "1" in log.read_text())
            failures = log.read_text().count("write failed")
            wait_for(lambda: log.read_text().count("write failed") >= failures + 3)
            configure(days=7)
            wait_for(lambda: applied + "7" in log.read_text().split(applied + "1")[-1])
            blocker.commit()
            wait_for(lambda: rows() >= count + 12)
            def old_rows():
                return blocker.execute("SELECT count(*) FROM samples WHERE timestamp_ms=?", (old,)).fetchone()[0]
            assert old_rows() == 1, "queued samples used obsolete retention"

            # Shorten retention while writes are blocked again.
            blocker.execute("BEGIN IMMEDIATE")
            failures = log.read_text().count("write failed")
            wait_for(lambda: log.read_text().count("write failed") >= failures + 2)
            configure(days=1)
            wait_for(lambda: log.read_text().count(applied + "1") == 2)
            blocker.rollback()
            wait_for(lambda: old_rows() == 0)
            process.terminate()
            assert process.wait(timeout=10) == 0, log.read_text()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    configure(storage=root / "absent" / "metrics.db")
    invoke("--config", str(config), "--once", success=False)
print("CLI, retention, hot reload, restart, SQLite recovery and SIGTERM passed")
