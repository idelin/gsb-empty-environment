# VT-d SLPT / IOTLB 可嵌入库

零外部依赖的 C++17 VT-d 二级页表（SLPT）与 IOTLB 失效模拟库。目标场景是虚拟化宿主机为直通 PCIe 设备维护 48 位 IOVA 到 HPA 的 4 级页表，并严格约束 DMA 越权、超级页局部修改和失效栅栏前的物理页回收。

## 关键保证

- 4 级 `PML4 -> PDPT -> PD -> PT` 页表，支持 4 KiB、2 MiB `PS=1`、1 GiB `PS=1` 叶项。
- 严格校验硬件保留位、`W=1 && R=0`（未启用只写域时）、HPA 对齐和地址宽度上限。
- `map` 在 IOVA/HPA 均自然对齐时直接生成超级页，并在后续映射补齐后自动合并相邻 4 KiB/2 MiB 项。
- `unmap`/`protect` 遇到局部超级页时先完整构造下级页表，再切换父项。2 MiB 项展开为 512 个保持原 HPA 偏移和权限的 4 KiB 项；1 GiB 项先展开为 2 MiB 项，命中区域再按需展开到 4 KiB。
- 空的 PT/PD/PDPT 表会从父项摘除并进入延迟释放队列。
- `translate` 对跨页 DMA 请求逐页检查映射和权限，默认还要求 HPA 连续；故障返回精确原因、IOVA、HPA 和页大小。
- `unmap` 释放的 HPA 口径和页表物理帧在对应 `INV_WAIT` 完成前只进入 `pending_free`，不会回到帧池。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `vtd_slpt`，CMake 别名 `vtd::slpt`。库和测试均以以下选项构建：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

测试包括定向验收用例和 2,000 次随机混合操作的独立页级模型对拍。

## 快速使用

```cpp
#include "vtd/slpt.h"

#include <cstdint>
#include <vector>

int main() {
    vtd::Slpt slpt;

    constexpr std::uint64_t iova = 0x40000000ULL;  // 1 GiB aligned
    constexpr std::uint64_t hpa  = 0x80000000ULL;  // 1 GiB aligned

    if (slpt.map(iova, hpa, vtd::kPage1G,
                 vtd::Permissions::read_write()) != vtd::Status::Ok) {
        return 1;
    }

    // Split only the target 4 KiB page; the other 511 entries retain their
    // original physical offset and permissions.
    if (slpt.unmap(iova + 0x123000ULL, vtd::kPage4K) != vtd::Status::Ok) {
        return 2;
    }

    const vtd::Translation dma =
        slpt.translate(iova + 0x124000ULL, vtd::AccessType::Write, 8U);
    if (dma.status != vtd::Status::Ok) {
        return 3;
    }

    // Software applies queued IOTLB invalidations. Frames remain pending
    // until the matching INV_WAIT completion.
    slpt.process_invalidation_queue();
    slpt.complete_inv_wait(slpt.last_inv_wait_sequence());
}
```

## 页表项格式

所有项按 64 位小端格式编码。`encode_entry_le`/`decode_entry_le` 提供字节序转换。

| 位 | 含义 |
|---|---|
| `0` | `R`，读允许；非零 `R` 或 `W` 表示存在 |
| `1` | `W`，写允许 |
| `2` | `SNP`，snoop |
| `3..6` | 保留，必须为 0 |
| `7` | `PS`，仅 PDPT/PD 合法 |
| `8..11` | 保留，必须为 0 |
| `12..51` | 4 KiB 对齐的 HPA |
| `52..63` | 保留，必须为 0 |

因此全部可写位集合为：

```text
R | W | SNP | PS | (HPA & 0x000FFFFFFFFFF000)
```

`validate_entry(entry, level)` 可以独立验证原始硬件项。配置 `physical_address_width` 默认 48，可设为 12..52；高位地址、跨过物理上限、超级页未对齐和保留位都会返回明确 `Status`。

## 映射接口

### `map`

```cpp
Status map(std::uint64_t iova, std::uint64_t hpa,
           std::uint64_t size, Permissions permissions);
```

- `iova`、`hpa` 和 `size` 必须 4 KiB 对齐，`size != 0`。
- 整个目标区间任一位置已有映射就返回 `Status::Overlap`，且在修改前完成检查。
- 物理地址和大小不得超过 `physical_address_width`。
- 默认拒绝 `W=1, R=0`；设置 `Config::allow_write_only = true` 后允许只写域。
- 同时满足自然对齐和覆盖整个叶区间时直接生成 2 MiB/1 GiB 超级页。
- 每次映射完成后自底向上尝试合并。例如连续映射 512 个 4 KiB 页后会合并为一个 2 MiB 项。

### `unmap`

```cpp
Status unmap(std::uint64_t iova, std::uint64_t size);
```

要求整个区间已映射；否则返回 `Status::NotMapped` 且不修改页表。局部命中超级页时执行原子展开，保留未命中部分的 HPA 偏移和权限。清空的下级页表进入延迟释放。

### `protect`

```cpp
Status protect(std::uint64_t iova, std::uint64_t size,
               Permissions permissions);
```

只更新权限，不改变 HPA。区间必须完整映射。整页命中时直接改叶项；局部命中时按 `unmap` 同样的规则展开超级页。目标权限与原权限一致时不会做无意义分裂。

### `translate`

```cpp
Translation translate(std::uint64_t iova, AccessType access,
                      std::uint64_t length);
```

- 每页校验存在性和 `R/W` 权限。
- 默认 `require_dma_continuity = true`：下一页的 HPA 必须等于上一页末尾，否则返回 `Status::Discontinuous`。
- 若设备支持分散聚合，可将该配置设为 `false`。
- 失败时 `fault_iova` 是第一个故障字节，`fault_hpa` 是该页已解析的物理地址（存在但权限不足时），`fault_page_size` 是故障叶大小。
- `translated_length` 是故障前已成功校验的前缀长度。

### `query`

`query(iova, MappingInfo&)` 返回该地址命中的叶项、页大小、HPA 基址、权限和原始 64 位项。未映射返回 `Status::NotMapped`，但页表结构仍有效。

## IOTLB 与释放屏障

默认配置会在页表修改时把选择性 `IOTLB_INV` 应用到软件 IOTLB 缓存，但被释放的物理帧和 HPA 口径仍等待队列中的 `INV_WAIT`。因此更新后的 `translate` 不会命中旧缓存，同时物理页不能过早回收。

```cpp
// unmap/protect/map 内部会排队 IOTLB_INV；有释放时还会排队 INV_WAIT。
slpt.unmap(iova, size);

PagePoolStats before = slpt.page_pool_stats();
// before.pending_free_frames > 0
// before.free_frames 尚未增加

slpt.process_invalidation_queue();       // 应用 IOTLB_INV
// 仍不能释放，INV_WAIT 尚未完成

slpt.complete_inv_wait(slpt.last_inv_wait_sequence());
PagePoolStats after = slpt.page_pool_stats();
// after.pending_free_frames == 0，帧已进入 free_frames

// HPA 只有在栅栏完成后才会出现在可回收队列中。
std::vector<vtd::ReleasedHpaRange> recyclable =
    slpt.take_released_data_ranges();
```

公开队列接口：

- `queue_page_invalidation(iova, size)`：页级选择性失效。
- `queue_domain_invalidation()`：域级失效。
- `queue_inv_wait()`：插入栅栏命令。
- `process_invalidation_queue()`：执行所有已排队 IOTLB 失效，INV_WAIT 进入待完成状态。
- `complete_inv_wait(sequence)`：模拟收到硬件完成；完成该栅栏及之前的所有栅栏，并释放对应延迟页。
- `fence_invalidations()`：处理队列并完成最新栅栏的便捷接口。

设置 `Config::invalidate_iotlb_on_update = false` 可模拟真实硬件中“页表已修改但缓存仍陈旧”的窗口；此时必须显式处理队列后才能看到新映射。

## 页池与 HPA 记账

- `live_page_tables`：当前可从根页表到达的页表帧数。
- `free_frames`：已通过栅栏、可复用的页表帧数。
- `pending_free_frames`：已从页表摘除但等待栅栏的页表帧数。
- `pending_data_release_bytes`：`unmap` 已移除但等待栅栏的映射字节数。
- `completed_data_release_bytes`：栅栏完成后累计确认的映射字节数。
- `pending_data_release_pages` / `completed_data_release_pages`：上述字节数的 4 KiB 页口径。
- `take_released_data_ranges()`：取出已通过栅栏的 HPA 区间，供调用方物理页分配器回收。

库只拥有页表帧。`unmap` 的 HPA 归调用方的物理页分配器所有，因此库把待回收 HPA 区间保留在 pending 队列，栅栏完成前 `take_released_data_ranges()` 不会返回它们。页表帧本身是堆内存支持的模拟帧，地址从 `Config::page_pool_base` 开始，栅栏完成前绝不进入复用列表。

## 文件

- `include/vtd/slpt.h`：公共 API。
- `src/slpt.cpp`：页表、翻译、IOTLB 与延迟释放实现。
- `tests/test_slpt.cpp`：定向验收测试。
- `tests/test_model.cpp`：随机模型对拍。

兼容包含路径：`<slpt.h>`、`<slpt.hpp>`、`<iommu.h>`、`<vtd/slpt.h>`、`<vtd/slpt.hpp>`、`<vtd/iommu.h>`。

库不使用锁；同一 `Slpt` 实例不应被多个线程并发修改。
