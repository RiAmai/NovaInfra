# NovaInfra SqlitePool 模块文档

[English](sqlite_pool.md) | **简体中文**

`NovaInfra::SqlitePool` 为 SQLite 提供一个线程安全的连接池。它固定采用一个独占 writer 和多个只读 reader，适合读多写少、需要明确事务边界的应用。连接和预编译语句都使用 RAII 管理。

## 模块架构

```mermaid
flowchart LR
    App[应用线程]
    Pool[ConnectionPool]
    Writer[独占 WriteConn]
    Readers[ReadConn 槽位]
    Lease[RAII lease]
    Statement[Statement]
    SQLite[SQLite / SQLCipher backend]
    Health[健康检查线程]

    App --> Pool
    Pool --> Writer
    Pool --> Readers
    Writer --> Lease
    Readers --> Lease
    Lease --> Statement
    Writer --> SQLite
    Readers --> SQLite
    Health -->|SELECT 1，替换失效连接| Pool
```

### 组件职责与数据流

- `ConnectionPool` 创建数据库句柄、应用 PRAGMA/post-open 配置，并协调一个 writer 和多个 reader 槽位。
- `WriteConn` 获得唯一写连接，负责写 SQL、事务和提交/回滚；`ReadConn` 从空闲槽位取得只读连接。
- `Statement` 封装预编译语句、绑定参数和逐行读取；它通过共享 lease 延长底层连接的生命周期。
- SQLite 后端可以是系统 SQLite、bundled SQLite 或 SQLCipher；密钥通过 `PoolOptions::encryptionKey` 配置，连接池会校验加密确实生效。
- `PoolOptions::healthCheckIntervalMs` 或 `checkpointIntervalMs` 大于零时启动后台维护线程：前者替换探测失败的空闲连接，后者定期执行 PASSIVE checkpoint。

### 并发、生命周期与失败处理

写连接是单槽位资源，调用 `write()` 的线程在其他写 lease 释放前阻塞；读连接按槽位并发，池满时
`read()` 阻塞等待。需要上限时使用 `write(timeout)` / `read(timeout)`，不等待时使用 `tryWrite()` /
`tryRead()`。连接对象不可复制，只能移动，析构自动释放 lease。事务只在 WriteConn 上执行，使用
`Transaction` 守卫或 `transaction()`。

lease 最后一次释放时（`WriteConn`、由它创建的 `Statement` 和 `Transaction` 都已析构），如果连接上
仍有未结束的事务，连接池会回滚并通过 `PoolOptions::onError` 报告，下一个写者不会继承它。

WAL、busy timeout、page cache 和额外 PRAGMA 在连接创建时应用。健康检查只处理空闲连接，避免与持有
连接的业务操作并发使用同一个 SQLite handle；`lastHealthCheck()` 提供最近一次检查结果。

### 依赖边界

`ConnectionPool` 析构时停止健康检查线程并等待其退出，随后释放连接。应用应让所有 ReadConn、WriteConn
和 Statement 在池销毁前释放。SqlitePool 依赖 `NovaInfra::Core`、线程库和 SQLite 后端，不依赖 Logger、
ThreadPool 或 EventBus。

## 构建与测试

启用模块并构建示例：

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
```

应用链接 `NovaInfra::SqlitePool`：

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS SqlitePool)
target_link_libraries(my_app PRIVATE NovaInfra::SqlitePool)
```

默认使用普通 SQLite。需要加密时见下文“加密（SQLCipher）”。

## 快速开始

```cpp
#include <novainfra/sqlite_pool/connection_pool.h>

#include <iostream>
#include <string>

int main()
{
    novainfra::sqlitepool::PoolOptions config;
    config.readConnections = 2;
    config.pageCacheSize = -2048; // 每个连接最多约 2 MiB page cache，按需分配。
    config.pragmas.emplace_back("foreign_keys=ON");

    novainfra::sqlitepool::ConnectionPool pool("notes.db", config);

    {
        auto writer = pool.write();
        writer.exec("CREATE TABLE IF NOT EXISTS notes ("
                    "id INTEGER PRIMARY KEY, title TEXT NOT NULL)");
        writer.transaction([](novainfra::sqlitepool::WriteConn &tx) {
            auto statement = tx.prepare("INSERT INTO notes(title) VALUES(?)");
            statement.bind(1, std::string("first note")).exec();
        });
    }

    {
        auto reader = pool.read();
        for (const auto &row : reader.query("SELECT id, title FROM notes ORDER BY id")) {
            std::cout << row.at("id") << ": " << row.at("title") << '\n';
        }
    }

    pool.integrityCheck();
}
```

完整示例位于 `modules/sqlite_pool/examples/sqlite_pool_example.cpp`。

## 连接模型和并发语义

- `ConnectionPool::write()` 获取唯一写连接。一个线程持有写连接时，其他线程会等待。
- 同一线程在仍持有写 lease（`WriteConn`、`Statement` 或 `Transaction` 未析构）时再次调用 `write()`
  会抛出 `SqliteError(SQLITE_MISUSE)`，不会阻塞等待自己释放；`tryWrite()` 返回空。例如不要在
  `transaction()` 回调里调用 `pool.optimize()`。检测依据是获取写连接的线程：把 `WriteConn` 移交给其他
  线程后，原线程在它释放前调用 `write()` 同样会得到该错误；这种情况下先等待接手的任务完成再获取。
- `ConnectionPool::read()` 从只读连接槽位中获取一个空闲连接。所有槽位忙时，调用线程会等待。
- `write(timeout)`、`read(timeout)` 超时返回 `std::nullopt`；`tryWrite()`、`tryRead()` 从不等待。
- 写 lease 可以在任意线程释放（例如把 `Statement` 交给其他线程析构）。
- `readConnections == 0` 时，连接数默认为 `max(hardware_concurrency, 4)`。
- `ReadConn` 和 `WriteConn` 只能移动，析构时自动释放 lease。
- 从连接创建的 `Statement` 会继续持有对应 lease，因此语句可以在连接对象离开作用域后继续使用。
- 不要在持有连接时执行无关的慢操作，否则会减少可用并发度。

## 主要 API

### `ConnectionPool`

| API | 作用 |
| --- | --- |
| `write()` / `write(timeout)` / `tryWrite()` | 获取独占写连接；后两者超时或忙时返回 `std::nullopt` |
| `read()` / `read(timeout)` / `tryRead()` | 获取一个只读连接 |
| `readPoolSize()` | 返回只读连接槽位数量 |
| `integrityCheck()` | 执行 `PRAGMA integrity_check`，失败时抛出异常 |
| `optimize()` | 执行 `PRAGMA optimize` |
| `checkpoint(mode[, timeout])` | 在写连接上执行 WAL checkpoint，返回 `CheckpointResult` |
| `checkHealth()` | 检查空闲连接并替换失效连接 |
| `lastHealthCheck()` | 返回最近一次健康检查结果 |
| `healthCheckTotals()` | 返回创建以来所有健康检查结果的累计值 |

### `ReadConn` 和 `WriteConn`

`ReadConn` 提供 `query(sql)` 和 `prepare(sql)`。`WriteConn` 额外提供 `exec(sql)`、`transaction(callback)`、
`inTransaction()` 和 `rollback()`；`begin()` / `commit()` 已弃用。

### 事务

```cpp
auto writer = pool.write();
novainfra::sqlitepool::Transaction tx(writer);  // BEGIN IMMEDIATE
writer.exec("UPDATE accounts SET balance = balance - 10 WHERE id = 1");
writer.exec("UPDATE accounts SET balance = balance + 10 WHERE id = 2");
tx.commit();  // 未调用 commit() 时析构自动 ROLLBACK
```

- 默认 `TransactionMode::Immediate`，在 BEGIN 时就取得数据库写锁，避免 deferred 事务在第一次写入时
  才因其他进程持锁而失败；也可选 `Deferred`、`Exclusive`。
- 连接上已有事务时，新的 `Transaction` 使用 SAVEPOINT（忽略 mode）：`commit()` 执行 RELEASE，
  回滚只撤销该守卫开启以来的修改。多个守卫必须按创建的逆序结束。
- `transaction(callback)` 等价于在守卫内执行回调后提交；回调抛出异常时回滚并重新抛出原异常，
  嵌套调用只回滚内层。
- `Transaction` 持有写 lease，原 `WriteConn` 移动或析构后仍然有效。
- `commit()` 失败（例如 `SQLITE_BUSY`）时守卫仍处于活动状态，析构时回滚；如果 SQLite 已自动回滚
  （`SQLITE_FULL`、`SQLITE_IOERR` 等），析构不会再报错。

### `Statement`

语句支持位置参数和命名参数：

```cpp
auto statement = writer.prepare(
    "INSERT INTO notes(title, priority) VALUES(:title, :priority)");
statement.bind(":title", std::string("important"))
         .bind(":priority", 2.0)
         .exec();
```

常用操作包括：

- `exec()` 执行写语句并重置语句。
- `query()` 返回拥有数据的 `RowSet`，每个字段以字符串保存。
- `step()` 逐行处理结果，配合 `columnInt`、`columnInt64`、`columnDouble`、`columnText` 和 `columnNull`。
- `columnTextView()` 返回 SQLite 内部文本的非拥有视图；该视图只在下一次 `step()`、`reset()` 或语句析构前有效。

想减少逐行处理时的内存分配，优先使用 `step()` 和类型化列访问器；只想一次取得全部结果时使用 `query()`。

## 配置

```cpp
novainfra::sqlitepool::PoolOptions config;
config.readConnections = 4;
config.pageCacheSize = -16000;       // 负值表示 KiB
config.busyTimeoutMs = 5000;
config.healthCheckIntervalMs = 30000;
config.journalMode = "WAL";
config.checkpointIntervalMs = 60000;
config.pragmas.emplace_back("foreign_keys=ON");
config.onError = [](int code, const std::string &message) {
    // 后台错误、遗留事务回滚等无法抛给调用者的问题
};
```

| 配置项 | 默认值 | 说明 |
| --- | --- | --- |
| `readConnections` | `0` | 自动选择 `max(硬件线程数, 4)` 个只读连接 |
| `pageCacheSize` | `-8000` | SQLite page cache；负值按 KiB 解释 |
| `busyTimeoutMs` | `5000` | SQLite 忙等待超时时间 |
| `healthCheckIntervalMs` | `30000` | 后台健康检查间隔；`0` 表示禁用 |
| `journalMode` | `WAL` | writer 使用的日志模式，通常保持 WAL；未生效时通过 `onError` 报告 |
| `walAutoCheckpointPages` | `1000` | writer 的 `PRAGMA wal_autocheckpoint`；`0` 关闭自动 checkpoint |
| `journalSizeLimit` | `64 MiB` | writer 的 `PRAGMA journal_size_limit`，WAL 重置后截断到该大小；`-1` 不限制 |
| `checkpointIntervalMs` | `0` | 后台 PASSIVE checkpoint 间隔；`0` 表示禁用 |
| `encryptionKey` | 空 | SQLCipher 密钥，见“加密” |
| `pragmas` | 空 | 应用于每个新连接的额外 PRAGMA 内容 |
| `onPostOpen` | 空 | 每个连接打开后调用（在密钥之后、busy timeout 和 PRAGMA 之前），参数表示 SQLite handle 和是否为 writer |
| `onError` | 空 | 接收无法抛出给调用者的错误；为空时写到 stderr。不得抛异常，不得获取连接池连接 |

WAL 模式下读写通常可以并行。只有清楚 SQLite 日志模式的影响时，才修改 `journalMode`。

## WAL checkpoint

`checkpoint(mode, timeout)` 在写连接上执行，不需要等所有读槽位空闲：

| 模式 | 行为 |
| --- | --- |
| `SQLITE_CHECKPOINT_PASSIVE`（默认） | 只复制不被读者快照占用的帧，不等待读者 |
| `FULL` / `RESTART` / `TRUNCATE` | 通过 SQLite busy handler 等待读者结束 |

等待写连接和等待读者共用同一个超时（默认 `busyTimeoutMs`），超时返回 `result.busy()`，不会无限
阻塞。其他 SQLite 错误抛出 `SqliteError`。`CheckpointResult` 还包含 WAL 帧数 `walFrames` 和已写回
的帧数 `checkpointedFrames`。

长时间运行的读事务（或未读完的 `Statement`）会让 WAL 持续增长。`checkpointIntervalMs` 开启后台
PASSIVE checkpoint（写连接忙时跳过本轮）；WAL 重置后由 `journalSizeLimit` 截断文件。

## 加密（SQLCipher）

配置阶段选择 SQLCipher 后端：

```bash
cmake -S . -B build -DNOVAINFRA_SQLITE_BACKEND=sqlcipher
# 或者：auto 找不到 SQLCipher 时让配置失败，而不是回退到明文 SQLite
cmake -S . -B build -DNOVAINFRA_SQLITE_BACKEND=auto -DNOVAINFRA_SQLITE_REQUIRE_ENCRYPTION=ON
```

然后通过 `encryptionKey` 传入密钥：

```cpp
config.encryptionKey = loadKeyFromSecretStore();
```

连接池在每个连接打开后立即调用 `sqlite3_key`，随后检查 `PRAGMA cipher_version` 并读取一次 schema：

- 非 SQLCipher 构建设置了密钥：构造函数在创建数据库文件之前抛出 `SqliteError(SQLITE_MISUSE)`。
- 链接到的库不是 SQLCipher（`cipher_version` 为空）：拒绝打开。
- 密钥错误：构造函数抛出 `SqliteError`。

错误信息不包含密钥。不要在 `onPostOpen` 中执行 `PRAGMA key`：如果链接的是普通 SQLite，它会被静默忽略，
数据以明文写入。

## 健康检查

连接池默认每 30 秒在后台用 `SELECT 1` 探测连接，也可以手动调用 `checkHealth()`：

```cpp
auto result = pool.checkHealth();
if (result.failed != 0) {
    // 记录无法重建的连接数量
}
auto latest = pool.lastHealthCheck();
```

`HealthCheckResult` 包含 `checked`、`healthy`、`replaced`、`failed` 和 `skippedBusy`。健康检查会跳过正在使用的
reader，writer 正在执行写操作时也不会被抢占。失效连接会被关闭并按原配置重建，重建失败的槽位在后续检查中
继续重试。如果关闭了后台健康检查（`healthCheckIntervalMs == 0`）且已没有任何健康或使用中的连接，`read()`/`write()`
会立即抛出 `SqliteError(SQLITE_CANTOPEN)`，避免在手动调用 `checkHealth()` 重建之前永久阻塞。`lastHealthCheck()` 只保留最近一轮的结果，监控应使用累计值 `healthCheckTotals()`；后台检查遇到
无法重建的连接时也会通过 `onError` 报告。

不需要后台监控时设置：

```cpp
config.healthCheckIntervalMs = 0;
```

## 错误处理和生命周期

SQLite 操作失败会抛出 `novainfra::sqlitepool::SqliteError`，可通过 `code()` 读取 SQLite 错误码：

```cpp
try {
    auto rows = pool.read().query("SELECT ...");
} catch (const novainfra::sqlitepool::SqliteError &error) {
    std::cerr << error.code() << ": " << error.what() << '\n';
}
```

连接池析构时会停止健康检查线程并关闭连接。应用应保证连接池的生命周期覆盖所有使用它的线程；不要在连接池析构后继续使用遗留的连接或语句。

## 生产使用建议

1. 使用 WAL，并把写事务控制在较小范围内。
2. 根据实际并发和查询耗时设置 reader 数量，不要一味调大。
3. 让 `ReadConn`、`WriteConn` 和 `Statement` 尽快离开作用域。
4. 大结果集使用 `step()`，避免一次性构造完整 `RowSet`。
5. 启用健康检查，并监控 `failed` 和 `replaced` 计数。
6. 定期在维护窗口调用 `integrityCheck()` 和 `optimize()`；用 `checkpointIntervalMs` 或定期
   `checkpoint()` 控制 WAL 大小，并检查 `CheckpointResult::busy()`。
7. 配置 `onError` 并接入日志或监控。出现遗留事务回滚，说明调用方漏了 commit。

## 长期运行服务的容量设置

生产环境应显式设置 reader 数和每个连接的 cache。默认 reader 数为 `max(hardware_concurrency, 4)`，另有一个 writer；默认 `pageCacheSize=-8000`，单位是 KiB。按默认值，64 核机器共有 65 个连接，page cache 预算约 508 MiB（实际按需分配），此外还有语句、结果集和 mmap 等内存。

健康检查逐个预留空闲读槽位，然后在锁外执行 probe、重开连接和 `onPostOpen`，期间其他槽位仍可借用或归还。`onPostOpen` 不应重入 `checkHealth()` 或等待同一预留槽位。

`query()` 的 `RowSet` 会把全部行列物化为字符串；浮点值按 `max_digits10` 输出以保留 double 往返精度，文本形式可能包含指数且不再固定六位小数。大结果集优先使用 `prepare()`、`step()` 和 `columnInt64/Double/TextView()` 流式读取；NULL 和空字符串需要用 typed API 的 `columnNull()` 区分。

基准输出中的 `batch-mean p95` 是对各批次平均耗时取的分位数；逐次 SELECT 测量输出单次操作的 P50/P95/P99，计时包含时钟和结果物化开销。峰值 RSS 是整个进程的历史最高值。
