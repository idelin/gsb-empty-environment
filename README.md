# NVMe 2.0 PRP / SGL 地址翻译库

零外部依赖的 C++17 库，用于 NVMe 控制器模拟器、virtio/NVMe 后端和存储引擎。
它把命令头中的 PRP/SGL 原始描述符翻译为经过边界检查的物理 DMA 段，并支持
物理连续段合并与主机内存往返拷贝。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `nvme::prp_sgl`。项目本身以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

```cmake
add_subdirectory(path/to/nvme_prp_sgl)
target_link_libraries(controller PRIVATE nvme::prp_sgl)
```

安装后也可使用：

```cmake
find_package(nvme_prp_sgl 1.0 CONFIG REQUIRED)
target_link_libraries(controller PRIVATE nvme::prp_sgl)
```

## PRP 翻译

```cpp
#include "nvme/prp_sgl.hpp"

nvme::HostMemory host_memory(0x10000000ULL, 1U << 20);

auto translation = nvme::translate_prp(
    host_memory,
    0x10000080ULL,       // PRP1，仅允许页内偏移
    0x10002000ULL,       // PRP2：剩余数据不超过一页时为数据页
    4096ULL - 0x80ULL + 1024ULL,  // 本次传输总字节数
    nvme::kPageSize4K);

if (!translation.ok()) {
    // translation.error.status / status_name(...)
}

for (const nvme::DmaSegment& segment : translation.segments) {
    // segment.address, segment.length, segment.logical_offset
}
```

支持 `4 KiB`、`16 KiB` 和 `64 KiB` MPS。`page_size_from_mps()` 将 NVMe
CC.MPS 编码 `0/2/4` 映射到上述页大小。

解析规则：

- `PRP1` 必须至少 4 字节对齐，允许页内起始偏移；首段长度取
  `min(total_length, page_size - (PRP1 & (page_size - 1)))`。
- 从第二个地址开始，数据页地址和 PRP List 页地址必须严格页对齐，否则返回
  `INVALID_FIELD`。
- 剩余数据不超过一页时，`PRP2` 是直接数据页；超过一页时 `PRP2` 指向
  PRP List。
- 多层 PRP List 的每一页可容纳 `page_size / 8` 个 8 字节小端条目。当前页
  不足以容纳全部剩余数据页时，前 `n - 1` 项为数据页，最后一项指向下一页
  PRP List。
- 所有物理地址 `address + length` 均做 64 位溢出检查；PRP List 环和超深链
  会返回 `PRP_LIST_CYCLE` / `PRP_LIST_TOO_DEEP`。

## SGL 翻译

SGL 表按 16 字节小端描述符解析：

| Type | 名称 | 解析行为 |
| ---: | --- | --- |
| 0 | `DATA_BLOCK` | 产生物理段，计入传输长度 |
| 1 | `BIT_BUCKET` | 读命令仅消耗逻辑长度；写命令返回 `BIT_BUCKET_NOT_ALLOWED` |
| 2 | `SEGMENT` | 指向后续描述符表，表中可继续出现 `SEGMENT`/`LAST_SEGMENT` |
| 3 | `LAST_SEGMENT` | 指向最后一张描述符表，该表内禁止再次出现 type 2/3 |

`SEGMENT` 和 `LAST_SEGMENT` 必须位于所属表的最后一项，其 Length 必须是非零
的 16 字节倍数并同时表示目标表的字节数。根表由调用方直接提供：

```cpp
std::vector<std::uint8_t> root_descriptors = /* 16-byte descriptors */;
auto translation = nvme::translate_sgl(
    host_memory, root_descriptors, transfer_bytes, nvme::Direction::Read);
```

所有 `DATA_BLOCK.length + BIT_BUCKET.length` 必须精确等于
`transfer_bytes`，否则返回 `DATA_SGL_LENGTH_INVALID`。未知 type、非法
`LAST_SEGMENT` 内嵌套、链环或超过 `SglOptions::max_chain_depth` 均返回
`SGL_DESCRIPTOR_TYPE_INVALID`。引用表越界或指向未映射内存返回
`MEMORY_ACCESS_ERROR`。链深另受 4096 层的硬上限保护，避免恶意输入耗尽调用栈。

## 段合并与数据拷贝

翻译结果默认自动合并同时满足以下条件的相邻段：

```text
previous.address + previous.length == next.address
previous.logical_offset + previous.length == next.logical_offset
```

第二个条件使 `BIT_BUCKET` 造成的逻辑空洞不会被错误合并。需要保留原始页粒度
时，将 `PrpOptions::coalesce` 或 `SglOptions::coalesce` 设为 `false`。

`copy_to_host()` 将控制器侧连续数据写入翻译后的物理段；
`copy_from_host()` 从物理段收集数据。两者都要求缓冲区至少覆盖
`translation.logical_length`。`copy_from_host()` 会把 `BIT_BUCKET` 对应的
逻辑空洞清零，便于可重复的往返测试。

```cpp
std::vector<std::uint8_t> device_payload(transfer_bytes);
auto to_host = nvme::copy_to_host(translation, device_payload, host_memory);

std::vector<std::uint8_t> roundtrip;
auto from_host = nvme::copy_from_host(translation, host_memory, roundtrip);
```

`MemoryAccess` 是可替换的主机内存后端。内置 `HostMemory` 支持一个或多个互不
重叠的物理区间，并可跨相邻区间读写；测试代码在 `tests/test_prp_sgl.cpp`。

## 错误码

`Status::INVALID_FIELD`、`Status::DATA_SGL_LENGTH_INVALID` 和
`Status::SGL_DESCRIPTOR_TYPE_INVALID` 对应 NVMe 语义中的字段/长度/描述符类型
错误。`Translation::error` 同时携带失败地址与已消费的逻辑偏移，便于控制器
返回合适的状态字段。
