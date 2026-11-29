# NVMe 2.0 ANA 多路径核心库

零外部依赖、header-only 的 C++17 ANA（Asymmetric Namespace Access）多路径决策库，面向企业级双活/多活 NVMe-oF 共享阵列。库负责 ANA Log Page 解析、RGC 防乱序、五态选路、负载均衡、受控 requeue 和 ANA 错误码驱动的透明重路由；实际 I/O 下发由调用方完成。

## 交付内容

- `include/nvme_ana.hpp`：完整实现与公开接口，仅依赖 C++17 标准库。
- `tests/test_nvme_ana.cpp`：无第三方测试框架的单元测试。
- CMake INTERFACE 目标 `nvme_ana::nvme_ana`，可直接被驱动/守护进程目标链接。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

测试目标固定使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。公开头文件也可单独做严格语法检查：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude -x c++ -fsyntax-only include/nvme_ana.hpp
```

## 快速集成

```cpp
#include "nvme_ana.hpp"

nvme_ana::AnaManagerConfig config;
config.max_retries = 3;
config.anatt_ms = 60000;
nvme_ana::AnaMultipath mp(config);

mp.register_path({1, 100, 0});
mp.register_path({2, 200, 0});
mp.set_namespace_paths(1, {1, 2});

const std::uint8_t* log_data = /* Get Log Page 返回的 ANA 数据 */;
const std::size_t log_size = /* 数据长度 */;
auto parsed = nvme_ana::parse_ana_log_page(log_data, log_size);
if (parsed.ok()) {
  const auto applied = mp.apply_ana_log(1, parsed.page);
  for (const auto& decision : applied.ready_ios) {
    /* 恢复后立即重派的 I/O */
  }
}

auto io = mp.submit(1, /* numa_node */ 0);
if (io.action == nvme_ana::IoAction::Dispatched) {
  /* 向 io.path 下发 I/O，并保留 io.io_id */
}

/* 完成时回传原始 NVMe 状态码 */
auto next = mp.complete(io.io_id, nvme_status);
```

## 核心语义

### ANA Log Page 与 RGC

`parse_ana_log_page()` 解析 NVMe 2.0 ANA Log Page 的 16 字节页头和紧随其后的多个 ANA Group 描述符。每个描述符包含 4 字节 ANA Group ID、4 字节 NSID 数量、8 字节 Change Count、1 字节 ANA State 和 NSID 列表。解析器进行边界、状态值、重复 Group 和重复 Namespace 校验，并支持日志页尾部的零填充。

每个 `PathId` 独立保存已接受的 `RGC`。`apply_ana_log()` 仅在报告 RGC 按 64 位序号算术严格更新时应用；乱序旧报告、重复报告直接返回 `ApplyStatus::StaleReport`，不会覆盖当前路径状态。`rgc_is_newer()` 使用半区间序号比较，因此 `0xFFFFFFFFFFFFFFFF -> 0` 的回绕被正确识别为更新。

### 五态选路

每个 `(PathId, NamespaceId)` 保存独立的 ANA 状态。`submit()`/`select_route()` 的规则为：

1. 仅考虑 `OPTIMIZED` 与 `NON_OPTIMIZED`。
2. 存在任意 `OPTIMIZED` 时绝不选 `NON_OPTIMIZED`；全部 `OPTIMIZED` 不可用时才降级。
3. 在选定状态层级内，先最小化 NUMA 距离，再最小化活跃队列深度。
4. 距离和队列深度均相同时按 Round-Robin 轮转。

NUMA 距离默认同节点为 0、不同节点为 1，可用 `set_numa_distance()` 配置具体拓扑。`numa_node < 0` 表示未知，此时距离退化为 1。

活跃队列深度在 `submit()` 成功派发时递增，在 `complete()` 返回时递减，因此选路会自动避开高负载路径。

### Requeue 与 anatt

当所有绑定路径都处于 `INACCESSIBLE`、`CHANGE` 或尚未获得有效状态时，I/O 进入内部 requeue 队列，返回 `IoAction::Requeued`。`deadline_ms = 入队时间 + anatt_ms`。

- `apply_ana_log()` 接受新报告后会立即尝试重派所有等待 I/O，恢复路径可直接返回 `IoAction::Dispatched`。
- `drain(now_ms)` 由调用方的定时器驱动；超过 deadline 的 I/O 返回 `IoError::AnattTimeout`。
- 若某 Namespace 的全部绑定路径都变为 `PERSISTENT_LOSS`，等待 I/O 在下一次状态更新时立即返回 `IoError::AllPathsPersistentLoss`，不必等 anatt 到期。
- deadline 本身仍允许最后一次恢复机会，只有 `now_ms > deadline_ms` 才判定超时。

### 数据面 ANA 错误

`complete()` 识别以下 Path-related 状态码：

| 常量 | 值 | 本地降级状态 |
| --- | --- | --- |
| `kNvmeScAnaPersistentLoss` | `0x0301` | `PERSISTENT_LOSS` |
| `kNvmeScAnaInaccessible` | `0x0302` | `INACCESSIBLE` |
| `kNvmeScAnaTransition` | `0x0303` | `CHANGE` |

错误会立即降级该路径上同 ANA Group 的所有 Namespace，并优先选择其他健康路径透明重派原 I/O，返回相同的 `io_id` 和 `IoAction::Dispatched`。状态降级不会把更严重的状态“升级”为较轻状态。重试次数超过 `max_retries` 后返回 `IoError::RetryExhausted`；非 ANA 错误不重试，返回 `IoError::NonAnaPathError`。

调用方必须保证被重试的 I/O 幂等安全：同一个 `io_id` 的重派表示完整请求重新下发，库不复制或修改数据缓冲区。

## 线程模型

`AnaMultipath` 的所有公开方法由内部 `std::mutex` 串行化，可从多个 I/O 完成线程并发调用。`apply_ana_log()` 返回的 `ready_ios` 应在释放管理锁后由调用方实际下发，避免在回调中再次进入库造成不必要阻塞。

## 测试覆盖

单元测试覆盖：

- ANA Log Page 多 Group/Namespace 解析、截断与非法状态拒绝；
- 旧 RGC 与 64 位回绕场景；
- 双活路径 ANA 错误透明重路由，全过程零失败；
- `INACCESSIBLE`/`CHANGE` 暂挂与恢复后立即重派；
- anatt 到期解阻；
- 全部 `PERSISTENT_LOSS` 快败；
- `OPTIMIZED -> NON_OPTIMIZED` 降级与恢复回切；
- NUMA 亲和、队列深度和 Round-Robin；
- ANA Group 级联降级与重试上限。
