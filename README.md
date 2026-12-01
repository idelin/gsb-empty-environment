# Maglev L4 Load Balancer Core

零外部依赖的 C++17 数据面库，提供：

- 可配置质数表长 `M` 的加权 Maglev 一致性哈希。
- IPv4/IPv6 五元组有状态 TCP 连接跟踪。
- 固定容量 LRU、FIN/RST 宽限期和闲置超时。
- 不可变快照的原子切换，以及长连接故障切换。

库按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 构建，不依赖第三方库。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
(cd build && ctest --output-on-failure)
```

安装后可被其他 CMake 工程导入：

```cmake
find_package(maglev CONFIG REQUIRED)
target_link_libraries(my_lb PRIVATE maglev::maglev_lb)
```

## Maglev 表

```cpp
#include <maglev/maglev.h>

std::vector<maglev::Backend> backends{
    {"node-a", 1, maglev::BackendState::Active},
    {"node-b", 2, maglev::BackendState::Active},
    {"node-c", 4, maglev::BackendState::Active},
};

maglev::MaglevTable table(65537);  // M 必须是质数
table.build(backends);

const maglev::FlowKey flow = maglev::FlowKey::tcp_v4(
    {10, 0, 0, 1}, {10, 0, 0, 2}, 40000, 443);
if (const maglev::Backend* backend = table.lookup(flow)) {
    // backend->id
}
```

构表规则：

- 仅 `Active` 且 `weight != 0` 的后端参与新表。
- 后端先按 `id` 排序，权重为 `w` 的后端生成 `w` 个独立虚拟副本；所有副本按稳定顺序轮询填充 `M` 个槽位。
- 每个副本用后端 `id + 副本序号` 生成两个稳定哈希，构造覆盖整个表长的置换；权重变化不会扰动其他副本的置换。
- 构表结果与输入顺序无关。删除一个后端时只有其原槽位迁移；新增后端时只迁移新后端取得的槽位，因此迁移率接近 `w_removed / Σw` 或 `w_added / (Σw + w_added)` 的理论下界。
- `build()` 是强异常安全的：校验失败时保留旧表。

## 连接跟踪与故障切换

```cpp
maglev::LoadBalancerOptions options;
options.table_size = 65537;
options.connection_tracker.capacity = 65536;
options.connection_tracker.idle_timeout = std::chrono::minutes(5);
options.connection_tracker.fin_timeout = std::chrono::seconds(30);
options.connection_tracker.rst_timeout = std::chrono::seconds(1);

maglev::LoadBalancer balancer(options);
balancer.update_backends(backends);

const auto decision = balancer.process(flow, maglev::TcpFlags::new_syn());
if (decision) {
    // decision->backend_id, decision->kind, decision->state
}
```

行为约定：

- 五元组按无方向的端点排序成规范键，TCP 正反两个方向命中同一条连接记录。
- 未知流只有 SYN 能创建连接记录并选择当前 Maglev 后端；未知非 SYN 包返回空。
- 已知连接优先回原后端，不重新做 Maglev 哈希。
- `Active` 同时接受新连接和存量连接；`Drain` 不进入新 Maglev 表，但存量连接继续保活；`DrainDead`（`Unavailable`）既不接受新连接，也会令存量连接立即故障切换到当前 Maglev 表。
- `SYN -> SynReceived`，后续 ACK 进入 `Established`；双向 FIN 进入 `FinWait`/`TimeWait`，异常关闭进入 `Closing`，RST 进入 `Closed`。FIN/RST 记录在宽限期内仍可转发最后几个报文，宽限期结束后过期。
- 固定容量满时淘汰 LRU 最旧记录；每个有效报文都会刷新 LRU，闲置超时会惰性删除记录。
- 连接表写操作由互斥量串行化；对外 `process()` 支持多线程并发调用。

## 原子快照

`LoadBalancer::update_backends()` 在数据面之外构造完整的新 `MaglevTable`，随后切换双缓冲快照槽的原子 active 索引。读者进入时先递增槽位读者计数、再复核 active 索引，退出时递减；写者只覆盖已无读者的非 active 槽：

- `MaglevTable::lookup()`、`slot_id()` 为纯只读、无锁查表。
- `select_new()` 与 `process()` 的数据面快照读取只使用原子索引、原子计数和裸指针读取，不获取互斥量。
- `snapshot()` 在读者保护窗口内复制 `shared_ptr`，可安全跨发布周期持有。
- 旧快照在对应槽读者计数归零后的下一次发布中回收；库最多保留两代快照，不存在悬空指针或快照泄漏。
- 更新与查表可并发执行；控制面更新之间由独立互斥量串行化。

## 测试覆盖

`tests/maglev_tests.cpp` 覆盖：

- 质数/合数校验与非法表长拒绝。
- 后端输入顺序无关性和重复 ID 拒绝。
- 加权槽位分布与采样误差上限。
- 单后端增删、加权删除的槽位迁移率。
- IPv4/IPv6 五元组区分、正反向连接归一化。
- 存量连接保活、DRAIN、DRAIN_DEAD/删除后故障切换。
- FIN/RST 宽限期、闲置过期、固定容量 LRU 淘汰。
- 多线程并发 Maglev 查表、连接处理和原子快照切换。
