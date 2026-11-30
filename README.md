# xfs_ag_allocator

零外部依赖的 C++17 分配组（Allocation Group, AG）空闲空间管理库。它在同一组
块上同步维护两棵定阶 B+ 树，并通过 AGFL 预留块解决 B+ 树分裂时分配自身元数据
块的递归问题。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标与测试目标都以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，
同时启用 `CMAKE_CXX_EXTENSIONS=OFF`。安装后可通过
`xfs_ag::allocator` 导入 CMake 目标。

## 快速开始

```cpp
#include "xfs_ag_allocator.hpp"

#include <iostream>
#include <string>

int main() {
    xfs_ag::Config config;
    config.block_count = 1U << 20U;
    config.order = 8;
    config.agfl_margin = 8;
    xfs_ag::Allocator ag(config);

    const auto extent =
        ag.SIZE_ALIGNED(64, 4096, /*sunit=*/8, /*swidth=*/64);
    if (!extent) {
        std::cerr << xfs_ag::to_string(ag.status()) << '\n';
        return 1;
    }

    if (!ag.free_extent(*extent)) {
        std::cerr << xfs_ag::to_string(ag.status()) << '\n';
        return 1;
    }

    std::string error;
    if (!ag.audit(&error)) {
        std::cerr << error << '\n';
        return 1;
    }
}
```

## 数据结构

- `bno` 树按键 `(start_blk, len)` 排序。
- `cnt` 树按键 `(len, start_blk)` 排序，长度相同时以起始块决胜。
- 两棵树使用相同阶数，叶节点保存完整的 `(start_blk, len)` 空闲区段；插入、
  删除、节点借用、节点合并和根收缩均在内部完成。
- 每次公开操作结束前，两棵树必须包含完全相同的区段集合，且 `bno` 顺序中的
  相邻空闲区段已经合并。
- `Allocator::audit()` 检查树键序、节点占用率、双树镜像、无相邻碎片、区间
  不重叠和块数守恒。

## AGFL 水位

```text
min_fl = 2 * (bno_height + cnt_height)
high   = min_fl + margin
```

每次对外分配或释放前都会重新平衡 AGFL：

- 低于 `min_fl` 时，从空闲树摘除单块补足。
- 高于 `high` 时，把多余块归还双树并自动合并相邻区段。
- B+ 树节点分裂优先复用已释放的节点块；复用池为空时从 AGFL 弹出元数据块，
  且绝不递归调用普通分配路径。
- `rebalance_agfl()` 可显式触发同一套水位检查。

块守恒口径为：

```text
free_block_count()
  + agfl_block_count()
  + allocated_block_count()
  + metadata_block_count()
  == total_blocks()
```

其中 `metadata_block_count()` 是 B+ 树元数据 arena 持有的块数。节点合并后
释放的块进入复用池，后续分裂优先复用，避免长时间运行后元数据块无限增长。

## 分配策略

### `EXACT_AT(blk, len)` / `allocate_exact(blk, len)`

要求 `[blk, blk + len)` 完全位于一个空闲区段内，精确切出该范围。左右残余
区段分别重新插入双树。

### `NEAR_BNO(target, min_len, max_len, align)` / `allocate_near(...)`

扫描目标块附近的空闲区段，在 `[min_len, max_len]` 内选择长度，并保证返回
起始块按 `align` 对齐。候选评分依次为：覆盖目标块、与目标的距离、产生残余
区段数、较大分配长度、较小起始块。

### `SIZE_ALIGNED(min_len, max_len, sunit, swidth)` / `allocate_size_aligned(...)`

沿 `cnt` 树的长短顺序寻找候选。返回区段起始块按 `sunit` 对齐，长度是
`lcm(sunit, swidth)` 的倍数；在满足长度区间的前提下选择剩余碎片最少的候选。
对齐裁切产生的左右残余都会重新插入双树。

## 释放语义

`free_extent(start, len)`：

- 支持释放一个完整分配，也支持释放已分配区间的子范围。
- 释放范围跨越多个连续的已分配区间时，会一并处理。
- 拒绝越界、整数溢出、重复释放或跨越未分配空洞的请求。
- 释放后与左右空闲邻区自动合并，不会留下相邻空闲区段。

## 接口摘要

- `allocate_exact` / `EXACT_AT`
- `allocate_near` / `NEAR_BNO`
- `allocate_size_aligned` / `SIZE_ALIGNED`
- `free_extent`
- `rebalance_agfl`
- `audit`, `trees_mirrored`, `no_adjacent_free_extents`
- `bno_extents`, `cnt_extents`, `allocated_extents`, `agfl_blocks`
- `bno_height`, `cnt_height`, `agfl_min`, `agfl_high`, 分裂/合并计数

`Allocator` 不提供内部锁；多线程使用时应由调用方按 AG 串行化操作。

## 测试

`tests/test_allocator.cpp` 覆盖：

- 多级分裂、借用和合并的随机分配/释放压力。
- 双树严格镜像和块守恒的周期性审计。
- AGFL 水位、预留块回流及分裂元数据消费。
- `sunit`/`swidth` 对齐、左右残余裁切与邻区合并。
- 重复释放、越界、溢出、阶数为 3 的边界树。
