# NovaMonitor host metrics service

English | [简体中文](novamonitor.zh-CN.md)

[NovaMonitor](../examples/novamonitor/) runs in the foreground on Linux. It reads `/proc/loadavg` and `/proc/meminfo` and writes samples to a local SQLite file. Inside a container, these values reflect the visible procfs and may differ from container resource usage.

## Write the first sample

Run the commands from the repository root with the [NovaInfra build dependencies](../README.md#requirements), all modules and C++ exceptions enabled. Tests and the query below use Python 3 with sqlite3. For a binary-only build, add `-DBUILD_TESTING=OFF` when configuring NovaMonitor and skip CTest.

```bash
cmake --preset linux-ninja-release
cmake --build --preset build-linux-ninja-release
cmake --install build/linux-ninja-release --prefix "$PWD/build/prefix-release"
cmake -S examples/novamonitor -B build/novamonitor -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$PWD/build/prefix-release"
cmake --build build/novamonitor
ctest --test-dir build/novamonitor --output-on-failure

app=build/novamonitor/novamonitor
config=examples/novamonitor/novamonitor.toml
"$app" --config "$config" --check-config
"$app" --config "$config" --once --set storage.path=build/demo.db
python3 - <<'PY'
import sqlite3
with sqlite3.connect('build/demo.db') as db:
    print(db.execute('SELECT * FROM samples ORDER BY id DESC LIMIT 1').fetchone())
PY
```

`--check-config` prints the merged configuration without opening the database or checking directory permissions. A successful `--once` exits with status 0 and reports `committed=1`. The result contains the primary key `id`, Unix time in milliseconds `timestamp_ms`, the 1-, 5- and 15-minute load averages `load1`, `load5`, `load15`, and `memory_total_bytes` and `memory_available_bytes` in bytes. Load averages differ from CPU utilization percentages.

## Run continuously and adjust the settings

```bash
cp examples/novamonitor/novamonitor.toml build/monitor.toml
build/novamonitor/novamonitor --config build/monitor.toml --set storage.path=build/demo.db
```

In another terminal, set `interval_ms` to 1000 in `build/monitor.toml`. Save it and look for `configuration applied`. An invalid edit logs an error and leaves the last valid settings active. For reliable updates, write a temporary file and rename it into place. Press Ctrl+C to stop.

Without `--config`, the program uses defaults and overrides with file watching disabled. An explicit file must be readable. Precedence from lowest to highest is defaults, TOML, environment, then repeated `--set KEY=VALUE` arguments. For example, `NOVAMONITOR_SAMPLING__INTERVAL_MS=2000` overrides the file and `--set sampling.interval_ms=1000` takes precedence over both.

| Key | Default | Valid values | Activation |
| --- | --- | --- | --- |
| `sampling.interval_ms` | 5000 | 100–3600000 ms | Live, interval changes trigger a sample |
| `storage.retention_days` | 7 | 1–3650 days | Live, checked on the next successful write |
| `storage.path` | `novamonitor.db` | File in an existing writable directory, relative to the working directory or absolute | Restart |
| `executor.workers` | 2 | 1–32 | Restart |
| `executor.capacity` | 16 | 1–1024, applied separately to event and task queues | Restart |
| `logging.level` | `info` | `debug`, `info`, `warn`, `error` | Live |

Live settings apply to the database currently open. To change the database path and retention
together, stop the service, edit the configuration, then start it. A path change during operation
requires a restart, while a retention change can already delete data from the active database.

Sampling and scheduling time can extend the configured interval. Each next sample is scheduled
from the end of the previous publish operation.

Reducing retention deletes older data. Cleanup runs on the first write, after retention changes and roughly once a minute thereafter. Each batch deletes up to 1000 rows. A full batch schedules another pass on the next successful write. The file may retain its size after deletions.

## Deploy with systemd

These commands assume the default static build and a `/usr/local` prefix. Installation ships templates. The first deployment copies them into system directories, preserving existing configuration and unit files. Adjust `ExecStart` if you change the prefix.

```bash
sudo cmake --install build/novamonitor --prefix /usr/local
templates=/usr/local/share/novamonitor
sudo test -e /etc/novamonitor.toml || sudo install -m 0644 "$templates/novamonitor.toml" /etc/novamonitor.toml
unit=/etc/systemd/system/novamonitor.service
sudo test -e "$unit" || sudo install -m 0644 "$templates/novamonitor.service" "$unit"
/usr/local/bin/novamonitor --config /etc/novamonitor.toml --check-config
sudo systemd-analyze verify "$unit"
sudo systemctl daemon-reload
sudo systemctl enable --now novamonitor.service
sudo journalctl -u novamonitor.service -n 30
```

The unit runs as a dynamic user. The working directory and writable state directory are both `/var/lib/novamonitor`. The default database is `novamonitor.db` in that directory. Keep the configuration readable by the dynamic user. Write access elsewhere may be restricted. Run `sudo systemctl restart novamonitor.service` after binary upgrades or changes that require a restart. Use `sudo systemctl disable --now novamonitor.service` to stop the service and disable automatic startup while retaining the data.

## Failures and shutdown

- Invalid startup settings or an inaccessible database cause a nonzero exit. The unit waits five seconds before restarting a failed process.
- EventBus delivers measurements in order through ThreadPool. Writer acquisition and SQLite busy waits each have a 250 ms timeout. A full queue rejects new samples. Failed writes lose the affected sample. Sampling continues through failures. Look for `state=degraded` and then `state=running` on recovery. Debug logs report `latency_us` from just before enqueue to commit.
- On SIGINT or SIGTERM, the process stops sampling and watching the file, drains events, shuts down the pool and prints a summary. The normal-load shutdown target is 10 seconds. Persistent locks or large queues can extend draining. The unit sets a 30-second stop timeout.
- Check `collected = accepted + rejected` and `accepted = committed + write_failed + dropped`. Rejected samples never entered the queue. Dropped samples were accepted and later discarded. The summary also reports `collection_failed`, `callback_failed`, `cleanup_failed` and rows `deleted`. A cleanup failure leaves the committed sample intact.

## Run a 72-hour stability test

```bash
python3 examples/novamonitor/tests/soak.py build/novamonitor/novamonitor build/soak-72h
```

Use a fresh directory for each run. Add `--seconds 65` for a short check. Each minute the script records cumulative CPU time, RSS, thread and file descriptor counts, database and WAL sizes, commits and latency in `resources.csv`. At the end it sends SIGTERM, checks the counters in `monitor.log` against the row count and verifies database integrity. Inspect the resource trends for sustained growth.
