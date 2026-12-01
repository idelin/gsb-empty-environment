# pg_guard 使用与验证说明

`pg_guard` 是零外部依赖的 C++17 PostgreSQL Wire Protocol v3 核验库，提供 `pg_guard::GuardSession` 双向字节流状态机、`pg_guard::WireReader` 增量帧解析和 `pg_guard::inspect_sql` 纯 SQL 词法核验。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试目标均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

不依赖 GoogleTest 等外部框架；`tests/test_pg_guard.cpp` 自带断言和 `main`，当前包含 323 项检查。

本机若 `/usr/bin/ar` 触发 Xcode 选择器错误，可在首次配置时指定 CommandLineTools 真实归档器：

```sh
cmake -S . -B build-strict \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
cmake --build build-strict --parallel
ctest --test-dir build-strict --output-on-failure
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_pg_guard.cpp src/pg_guard.cpp -o pg_guard_tests
./pg_guard_tests
```

## 代理核心接入

```cpp
#include "pg_guard/pg_guard.hpp"

pg_guard::Policy policy;
pg_guard::GuardSession guard(policy);

pg_guard::FeedResult client_result =
    guard.feed_client(client_bytes.data(), client_bytes.size());
if (!client_result.ok()) {
  // client_result.issue.code / message 用于日志、指标和断连决策。
}

pg_guard::FeedResult server_result =
    guard.feed_server(server_bytes.data(), server_bytes.size());
if (!server_result.ok()) {
  // 例如 WeakAuthenticationMd5、UnsupportedSaslMechanism。
}
```

`FeedResult::needs_more` 表示当前字节尚不足以组成完整帧；`accepted == false` 且 `issue.code != None` 表示策略或协议核验失败，会话随后进入 `blocked()` 状态。

TLS 终结层完成握手并取得证书后，可提供 `tls-server-end-point` 绑定数据：

```cpp
pg_guard::TlsChannelBinding binding;
binding.tls_active = true;
binding.server_end_point_sha256 = certificate_sha256;
guard.set_tls_channel_binding(binding);
```

纯 SQL 核验可独立调用：

```cpp
pg_guard::SqlReport report = pg_guard::inspect_sql(sql, pg_guard::Policy{});
if (!report.accepted) {
  // MultipleSqlStatements / SqlLexicalError / ForbiddenSqlCommand
}
```

## 已实现的关键约束

- 解析 `StartupMessage(0x00030000)`、`SSLRequest(80877103)`、`GSSENCRequest(80877104)`、`CancelRequest(80877102)`，以及 1 字节类型 + 4 字节大端长度的常规帧。
- SSL/GSS 请求后、收到服务端原始 `S/N` 或 `G/N` 响应前，拒绝同一客户端流中的任何后续字节，覆盖单包合并和跨 `feed` 缓冲抢跑。
- 只有 `AuthenticationOk(0)` 与 `ReadyForQuery(I/T)` 均完成后才放行 `Q/P/B/E/d`。
- 拒绝 `AuthenticationCleartextPassword(3)` 和 `AuthenticationMD5Password(5)`；`AuthenticationSASL(10)` 的机制必须在 `SCRAM-SHA-256` / `SCRAM-SHA-256-PLUS` 白名单内。
- `SCRAM-SHA-256-PLUS` 校验 `p=tls-server-end-point` GS2 头和客户端最终消息中的通道绑定哈希。
- SQL 切分覆盖单引号字符串及 `''`/E 串转义、双引号标识符及 `""`、`$tag$...$tag$`、嵌套块注释和 `--` 行注释。
- 默认拒绝一个 `Query`/`Parse` 中的多个可执行语句，并拦截 `COPY ... FROM PROGRAM`、`ALTER ROLE/USER`、`SET ROLE/SESSION AUTHORIZATION` 等管理命令。
- Extended Query 跟踪命名/匿名 `Parse`、`Bind`、`Execute`、`Close`、`Sync`，校验 Bind 参数数量、格式码、Parse 声明、Portal 存在性和租户归属。

## 测试覆盖

`tests/test_pg_guard.cpp` 覆盖：

- SSLRequest 与后续 Query 合并在同一缓冲区的缓冲注入，以及分块到达后的抢跑。
- Cleartext、MD5 和非白名单 SASL 机制降级。
- 美元符引用、嵌套注释、行注释、引号/标识符中的真假分号。
- 多语句走私和危险管理命令的混淆形式。
- 未认证 `Q/P/B/E/d` 拦截。
- Parse/Bind/Execute/Sync/Close 正常流程及未知语句、未知 Portal、参数数量和格式码错误。
- 跨租户命名 Prepared Statement/Portal 复用。
- SCRAM-SHA-256-PLUS 正确通道绑定、无 TLS 和证书哈希不一致。
- Startup/SSL/GSS/Cancel 帧编码解析与截断长度错误。
