多租户 GPU 推理运行时在同时服务低延迟在线请求与高吞吐离线长上下文作业时，频繁申请与释放不同阶大小的显存区间会产生严重外部碎片，且当高优先级请求到达而显存不足时必须能安全暂停并换出（Swap-out）低优先级在途作业以腾出连续显存。请为推理资源管理器实现可导入的 Go 显存伙伴分配（Buddy Allocator）与抢占换出准入包（仅用标准库）。包需管理 2 的幂次块大小的伙伴显存池，实现 O(log N) 块分裂分配、释放时相邻伙伴地址自动递归合并（Coalescing）与碎片率统计；当高优请求因空闲显存不足或碎片无法满足连续阶需求时，按租户优先级与已运行代价挑选最小集合的低优在途请求触发抢占换出（挂起并暂存至宿主内存配额池），释放合并后满足高优请求，并在显存充裕时按防饥饿老化策略恢复被换出请求继续执行。通过高并发碎片压测、嵌套抢占与宿主换出池上限边界测试验证显存地址零重叠、零泄漏与防饥饿恢复。

## 实现概览

仅使用 Go 标准库，模块路径 `prescreen.local/ps-d6cc08b3c6`，包含两个可导入包：

- `buddy`：并发安全的 2 次幂伙伴显存分配器。池总大小与叶子块大小均为 2 的幂；`Allocate` 将请求向上取整到阶 `k`，沿空闲阶链表向上找可用大块并向下分裂，复杂度 O(log N)；`Free` 把块挂回对应阶链表后，按 `addr ^ blockSize(order)` 定位伙伴并递归合并（Coalescing）。提供 `Stats`（已用/空闲/内部碎片/最大空闲块/外部碎片率 `1 - largestFree/free`/各阶计数/合并次数）、`Clone`（影子副本，供准入规划 dry-run）与 `Verify`（对齐、区间零重叠、合并不变量、字节账目校验）。
- `admit`：抢占换出准入包。`Manager` 组合 `buddy.Allocator` 与有界宿主配额池 `hostPool`，维护作业注册表、租户配额、生命周期事件日志与统计。高优请求直接分配失败（`buddy.ErrNoContiguous`，含耗尽与碎片两种情形）后，规划器枚举目标阶的所有对齐槽位，建立槽位-占用作业索引，对每个“全部占用者优先级严格更低”的槽位计算候选集合：基数（受害者数量）最小优先，其次租户优先级总和、已运行代价 `RunCost` 总和、换出字节数与确定性 ID/槽位 tie-break；候选还需通过宿主全局/租户配额检查与 `Clone` 影子分配验证。执行时在同一把管理器锁内原子完成：宿主配额预留 → 释放 GPU 块并递归合并 → 受害者标记 `swapped`（记录换出时间/次数）→ 新请求分配。
- 恢复：`ReclaimAt(now)` / `Reclaim()` 按老化有效优先级 `priority + wait/AgingInterval` 降序（同序按换出时间、ID）依次尝试 swap-in，能容纳的立即恢复并归还宿主配额，放不下的跳过且继续尝试更小作业；`Complete` 释放作业后自动触发一轮恢复；`RunReclaimer(ctx, interval)` 提供可选后台驱动。老化保证长时间等待的低优作业最终超过短期等待的高优作业，消除饥饿。

## 快速使用

```go
import (
    "time"

    "prescreen.local/ps-d6cc08b3c6/admit"
)

func main() {
    m, _ := admit.NewManager(admit.Config{
        GpuTotalBytes:    64 << 20, // 64 MiB 伙伴池
        GpuMinBlockBytes:  1 << 20,  // 1 MiB 叶子块（max order 6）
        HostSwapCapacity: 256 << 20,// 宿主换出配额上限
        AgingInterval:    time.Second,
    })
    m.RegisterTenant(admit.Tenant{ID: "online", Priority: 10})
    m.RegisterTenant(admit.Tenant{ID: "batch", Priority: 1, HostQuotaBytes: 64 << 20})

    job, err := m.Admit(admit.Request{
        ID: "req-1", TenantID: "online", Priority: 10,
        MemBytes: 8 << 20, RunCost: 0,
    })
    if err != nil { /* 宿主配额不足且无可行抢占集时返回 ErrSwapPoolFull / ErrAdmissionRejected */ }
    _ = job

    // 作业完成后释放 GPU 并自动老化恢复被换出作业；也可显式调用：
    m.Reclaim()
    _ = m.Verify() // 零重叠 / 零泄漏 / 账目一致自检
}
```

## 测试与验证

```bash
go test ./... -count=1
go test -race ./... -count=1
go test ./admit/ -run TestConcurrentFragmentationStress -count=1
```

覆盖点：

- `buddy/buddy_test.go`：阶数表、确定性地址与递归合并序列（64 叶子交替释放后碎片率 31/32、2KiB 请求被拒、奇数叶子释放后 63 次合并整池复原）、克隆隔离、16 协程 ×300 轮随机 churn 后 `Verify` 零重叠零账目漂移。
- `admit/admit_test.go`：最小集合选择（16 个 2KiB 作业的槽位对中选最便宜 pair）、同/高优先级保护、两轮嵌套抢占链（P5 被 P9 单点接管，事件顺序 `L0..L3,P5`）、老化防饥饿端到端（J0 以有效优先级 21 先于 Y=13 恢复并最终全部收敛）、宿主池 8KiB 上限精确边界与 `ErrSwapPoolFull` 原子拒绝、配额回收后重抢占、租户配额引导选槽、16 协程 ×25 作业高并发碎片压测（持续产生数十次抢占/换出/恢复，校验并发 `Verify`）。
- 每个场景测试的 `t.Cleanup` 都会执行 `Manager.Verify`，交叉校验分配器不变量、作业-块归属（无孤儿块即零泄漏）、宿主预留与租户配额账目。
