# rdma_sim — ODP / mmu_notifier / SRQ 嵌入式仿真库

零外部依赖的 C++17 头文件库，仿真支持 On-Demand Paging（ODP）的 RDMA 设备：
双模式内存区域（MR）注册、Scatter-Gather DMA 翻译与权限校验、缺页按需填充、
`mmu_notifier` 区间失效序列栅栏，以及多 QP 共享接收队列（SRQ）的一次性
低水位事件。

## 构建

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

所有目标均以
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Werror`
编译，库本身是 `INTERFACE` 目标 `rdma_sim::rdma_sim`，仅依赖 pthread。

## 模块

- `include/rdma_sim/types.hpp`：状态码、SGE、MR 描述、WQE、事件、统计。
- `include/rdma_sim/interval_tree.hpp`：treap 区间树，子树 `max_end` 裁剪，
  每个区间带嵌套失效引用计数（活跃失效计数）。
- `include/rdma_sim/notifier.hpp`：`mmu_notifier` 模型，维护单调递增
  `notifier_seq`、活跃区间树、`invalidate_range_start/end` 与提交栅栏
  `commit_fence`。
- `include/rdma_sim/address_space.hpp`：虚拟地址空间、PTE、页帧代际号、
  换出/换入/迁移/`munmap`、CPU 访问。
- `include/rdma_sim/device.hpp`：MR 注册表（LKey/RKey、权限、NIC 翻译表）、
  ODP 缺页器、SGL DMA、`advise_mr(PREFETCH)` 异步工作线程、OS 失效入口。
- `include/rdma_sim/srq.hpp`：SRQ WQE 池、`srq_limit` 一次性低水位事件、
  多 QP 共享。

## ODP 失效栅栏协议

1. 缺页器先检查目标页是否落在活跃失效区间，若是则等待 `wait_idle` 后重试。
2. 采样 `notifier_seq`，随后读取页表并在缺页时拉入物理页。
3. 提交 NIC 翻译前调用 `commit_fence`：若区间仍有活跃失效，或序列号已变化，
   丢弃本次物理地址并重试，绝不把陈旧/已换出页写入 NIC 翻译表。
4. 页帧带 `generation + alive`：迁移/换出退役旧帧，新帧获得新代际号；
   任何陈旧翻译在 DMA 取帧时被审计并计入 `stale_stomps`。

锁层级固定为 `Device 递归互斥 -> MmuNotifier 共享互斥 -> AddressSpace 互斥`，
失效与缺页提交均在该顺序内完成，避免锁序反转。

## SRQ 语义

消费 WQE 后，剩余可用数从 `>= srq_limit` 跌破 `< srq_limit`（且
`srq_limit > 0`）时，精确发射一次 `IBV_EVENT_SRQ_LIMIT_REACHED` 等价事件，
并自动把 `srq_limit` 清零；必须重新 `modify_srq` 才能再次武装。若重新武装时
当前可用数已低于新阈值，则立即发射一次事件。

## 审计与测试

- 27 个单元测试覆盖：treap 区间树随机对照、双模式 MR、LKey/RKey 与远程权限、跨页 SGL 越界拦截、
  ODP 缺页重试避让失效、活跃失效等待、换出/迁移代际号、隐式/显式
  `advise_mr(PREFETCH)`、SRQ 一次性低水位与多 QP 共享。
- `rdma_sim_audit` 并发压力审计：4 个 DMA 线程 + 2 个换出/迁移线程，
  并在缺页填充窗口内注入确定性迁移；断言 `stale_stomps == 0`、
  至少发生一次栅栏重试、所有完成的 DMA 命中最新有效物理页。
