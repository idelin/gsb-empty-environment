# mcbin — 嵌入式 C++17 Memcached 二进制协议与 CAS 存储内核

零外部依赖（仅 C++17 标准库）的静态库，提供 Memcached Binary Protocol
（magic `0x80`/`0x81`、24 字节大端头）的增量帧解码器、响应编码器，以及带
64 位单调 CAS 与虚拟时钟 TTL 的线程安全内存存储引擎。

## 组件

- `include/mcbin/protocol.h` / `src/protocol.cpp`
  - `RequestDecoder`：流式状态机，支持任意字节拆包/粘包（逐字节喂入也可正确重组），
    坏 magic、超长帧、extras+key 越界均抛出致命协议错误。
  - `encode_request` / `encode_response`：严格按大端布局写 24 字节头与三段体
    （extras / key / value）。
  - 全部操作码与状态码常量（`Opcode`、`Status`，含 `KEY_EXISTS=0x0002`）。
- `include/mcbin/store.h` / `src/store.cpp`
  - `Store`：互斥锁保护的键值引擎，CAS 每次成功变更单调递增且永不为 0。
  - `VirtualClock` / `ManualClock` / `SystemClock`：可注入虚拟时钟。
  - TTL 规则：`0` 永不过期；`< 2592000`（30 天秒数）按相对秒解析为
    `now + ttl`；`>= 2592000` 视为绝对 Unix 时间戳；`now >= expire_at` 即过期并惰性驱逐。
  - 算术：十进制计数器，自增溢出返回 `INVALID_ARGUMENTS`，自减在 0 处钳制。
- `include/mcbin/session.h` / `src/session.cpp`
  - `Session`：单连接协议状态，`feed()` 接收任意字节块，`pump()` 按请求处理顺序
    追加响应，`Opaque` 逐帧原样回传，保证管线严格保序。

## Quiet 与 No-op 栅栏语义

- Quiet 变体（`GetQ`/`GetKQ`/`SetQ`/`AddQ`/`ReplaceQ`/`DeleteQ`/`IncrementQ`/
  `DecrementQ`/`AppendQ`/`PrependQ`/`FlushQ`/`GATQ`/`QuitQ`）成功时不产生响应；
  出错时仍立即回错误帧（与上游 memcached 行为一致，错误永不被静默吞掉）。
- `GetQ` 未命中静默；`GetKQ`/`GATQ` 命中时回包并携带 key/value。
- `No-op` 始终回包，作为管线栅栏使此前 Quiet 成功结果可被客户端观测；
  响应顺序严格等于请求处理顺序，不会发生静默帧/正常帧错位。

## 支持的操作码

Get/GetQ/GetK/GetKQ、Set/Add/Replace（含 Q）、Delete/DeleteQ、
Increment/Decrement（含 Q）、Append/Prepend（含 Q）、Touch、GAT/GATQ、
No-op、Flush/FlushQ、Version、Quit/QuitQ、Stat（空结束帧）。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/mcbin_demo
```

测试套件（无第三方框架，断言宏见 `tests/test_util.h`）：

- `test_framing`：大端编解码、逐字节/随机块/头体拆分等任意拆包边界、坏 magic。
- `test_store`：CRUD、Add/Replace、Append/Prepend、CAS 单调与冲突、
  30 天 TTL 分界与绝对时间戳、Touch/GAT、算术边界、flush 与惰性驱逐。
- `test_session`：Quiet+No-op 混合管线、Opaque 保序回传、全操作码、
  CAS 冲突映射 `KEY_EXISTS`、语义错误与致命帧错误区分、随机分片压测对比基准流。
- `test_concurrency`：8 线程乐观 CAS 争用（成功/冲突计数守恒）与混合读写压测。

已在 `-Wall -Wextra -Wpedantic` 零警告下通过，并经 AddressSanitizer +
UndefinedBehaviorSanitizer 与 ThreadSanitizer 验证。

## 嵌入方式

```cpp
#include "mcbin/session.h"
mcbin::ManualClock clock;
mcbin::Store store(clock);
mcbin::Session session(store);
session.feed(tcp_bytes, len);   // 任意大小的 TCP 分片
session.pump();                 // 处理完整帧，追加保序响应
auto out = session.drain_output();
```
