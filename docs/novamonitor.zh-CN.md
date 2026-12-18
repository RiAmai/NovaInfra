# NovaMonitor 主机指标服务

[English](novamonitor.md) | 简体中文

[NovaMonitor](../examples/novamonitor/) 是独立的 Linux 前台程序。它读取当前进程可见的 `/proc/loadavg` 和 `/proc/meminfo`，把采样结果写到本机 SQLite 文件。容器里的数据取决于挂载的 procfs，不能直接当作容器配额使用量。

## 写入第一条记录

在仓库根目录执行。需要 [NovaInfra 的构建依赖](../README.zh-CN.md#环境要求)、所有模块和 C++ 异常支持。测试与下方查询使用带 sqlite3 的 Python 3。只构建程序时可在第二次配置 CMake 时传入 `-DBUILD_TESTING=OFF` 并跳过 CTest。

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

`--check-config` 输出合并后的配置，不打开数据库，也不检查目录写权限。`--once` 成功写入一条记录时返回 0，摘要中应有 `committed=1`。查询结果按顺序为主键 `id`、Unix 毫秒时间戳 `timestamp_ms`、1/5/15 分钟平均负载 `load1`、`load5`、`load15`，以及以字节计的 `memory_total_bytes` 和 `memory_available_bytes`。负载值不代表 CPU 百分比。

## 持续运行和调整配置

```bash
cp examples/novamonitor/novamonitor.toml build/monitor.toml
build/novamonitor/novamonitor --config build/monitor.toml --set storage.path=build/demo.db
```

在另一个终端把 `build/monitor.toml` 的 `interval_ms` 改成 1000，保存后观察 `configuration applied`。无效配置会触发错误日志，服务继续使用上次有效值。建议先写临时文件，再原子替换。按 Ctrl+C 停止。

不传 `--config` 时使用默认值和覆盖项，关闭文件监听。显式指定的文件必须可读。优先级从低到高依次为默认值、TOML、环境变量、可重复使用的 `--set KEY=VALUE`。例如 `NOVAMONITOR_SAMPLING__INTERVAL_MS=2000` 会覆盖文件中的采样间隔，命令行 `--set sampling.interval_ms=1000` 优先级更高。

| 配置键 | 默认值 | 取值范围 | 生效方式 |
| --- | --- | --- | --- |
| `sampling.interval_ms` | 5000 | 100–3600000 毫秒 | 热更新，间隔变化时立即采样 |
| `storage.retention_days` | 7 | 1–3650 天 | 热更新，下次成功写入时检查 |
| `storage.path` | `novamonitor.db` | 文件路径，父目录须存在且可写。相对路径以工作目录为准 | 重启 |
| `executor.workers` | 2 | 1–32 | 重启 |
| `executor.capacity` | 16 | 1–1024，分别限制事件队列和任务队列 | 重启 |
| `logging.level` | `info` | `debug`、`info`、`warn`、`error` | 热更新 |

热更新作用于当前打开的数据库。同时调整数据库路径和保留期时，应先停服务，修改配置后再启动。
运行中修改路径需要重启，保留期修改则可能已经删除当前数据库中的旧记录。

采样和调度耗时会延长实际间隔。每次发布样本后，程序按当前时刻加配置间隔安排下一次采样。

缩短保留期会删除旧数据。第一次写入、保留期变更后及之后约每分钟检查一次，每批最多删除 1000 行。满批时，下次成功写入继续清理。删除行不会保证数据库文件立即缩小。

## 部署到 systemd

以下命令适用于默认静态构建和 `/usr/local` 前缀。安装时仅提供模板，首次部署才复制到系统目录。已有配置和单元会保留。更换前缀时同步调整单元里的 `ExecStart`。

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

单元使用动态用户，工作目录和可写状态目录均为 `/var/lib/novamonitor`，默认数据库为其中的 `novamonitor.db`。保持配置文件对动态用户可读，其他目录可能受写入限制。升级程序或修改需要重启的配置后执行 `sudo systemctl restart novamonitor.service`。执行 `sudo systemctl disable --now novamonitor.service` 可停止并取消开机启动，数据会保留。

## 故障与退出

- 启动时配置无效或数据库打不开会返回非零状态。单元在进程异常失败后等待 5 秒再尝试启动。
- 事件总线通过线程池按序投递同类样本。写连接等待和 SQLite 忙等待各设为 250 毫秒。队列满时拒绝新样本，写入失败的样本不会重放。服务继续采样，出现故障时可看到 `state=degraded`，恢复后可看到 `state=running`。debug 日志中的 `latency_us` 表示从入队前到提交的微秒数。
- 收到 SIGINT 或 SIGTERM 后，服务停止采样和文件监听，排空事件，关闭线程池，输出摘要。正常负载下目标为 10 秒内退出。持续锁库或大队列可能延长排空时间，systemd 停止超时为 30 秒。
- 核对 `collected = accepted + rejected` 和 `accepted = committed + write_failed + dropped`。其中 `rejected` 表示未入队，`dropped` 表示接收后丢弃。`collection_failed`、`callback_failed` 和 `cleanup_failed` 分别统计采集、回调和清理错误。`deleted` 是已清理行数。清理失败不会撤销已提交的样本。

## 72 小时稳定性验证

```bash
python3 examples/novamonitor/tests/soak.py build/novamonitor/novamonitor build/soak-72h
```

每次使用新目录。加 `--seconds 65` 可以先做短测。脚本每分钟把累计 CPU 时间、常驻内存、线程数、文件描述符数、数据库和 WAL 大小、提交数及延迟写入 `resources.csv`。结束时发送 SIGTERM，核对 `monitor.log` 的计数、数据库行数和完整性。还需查看资源曲线，判断是否存在持续增长。
