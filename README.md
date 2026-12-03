# vbtree

`vbtree` 是一个仅依赖 C++17 标准库的可嵌入变长 B-Tree 页面与溢出页链引擎。其磁盘页布局遵循 SQLite B-Tree 页的核心约定：

- 8 字节叶页页头 / 12 字节内部页页头；
- Cell Pointer Array 从页头之后向前生长；
- 变长 Cell 内容区从可用页尾向前生长；
- 删除产生的空洞按页内偏移升序组织为单向 Freeblock 链表；
- 1-3 字节零碎空洞计入 Fragmented Free Bytes；
- 当总空闲空间足够、但不存在可容纳 Cell 的连续块时，原地 Defragment；
- 大页使用 2 字节偏移，`65536` 由零值表示。

## 目录

```text
include/vbtree/page.hpp       B-Tree 页头、Cell Pointer Array、Freeblock、碎片整理
include/vbtree/overflow.hpp   PageStore、OverflowChain、内存页分配器
include/vbtree/leaf.hpp       SQLite 表叶 Cell 编解码与高层记录接口
src/                          对应实现
tests/test_main.cpp           边界、随机、极限填充与跨页回收测试
```

公开聚合头文件为 `#include "vbtree/vbtree.hpp"`。

## 页格式

页头字段与 SQLite 的页内 B-Tree 头一致：

| 偏移 | 字节 | 字段 |
| ---: | ---: | --- |
| 0 | 1 | 页类型：`0x02`/`0x05`/`0x0A`/`0x0D` |
| 1 | 2 | 首个 Freeblock 偏移，`0` 表示无 |
| 3 | 2 | Cell 数量 |
| 5 | 2 | Cell 内容区起始偏移；`0` 表示 `65536` |
| 7 | 1 | Fragmented Free Bytes（1-3 字节空隙总和） |
| 8 | 4 | 内部页最右子页号（仅 12 字节页头） |

Freeblock 头部为 4 字节：

| 相对偏移 | 字节 | 字段 |
| ---: | ---: | --- |
| 0 | 2 | 下一个 Freeblock 偏移，`0` 表示链尾 |
| 2 | 2 | Freeblock 大小，至少 4 |

所有多字节整数采用大端序。`PageHeader`、`readPageHeader()` 和
`writePageHeader()` 可独立用于已有页镜像的解析与写入。

### 大页边界

可用页大小上限为 `65536`。Cell Pointer Array 中的偏移和 Freeblock
偏移本身仍为 2 字节，因此 Cell 起点最大为 `65535`。只有
Cell 内容区起始偏移在页为空、位于 `65536` 时写作零。`readPageHeader()`
会在 `usableSize == 65536` 时将零解码成 `65536`；较小页中的零起始值
会被视为损坏。

## 页管理 API

```cpp
#include "vbtree/vbtree.hpp"

vbtree::PageConfig config;
config.pageSize = 4096;
config.type = vbtree::PageType::LeafTable;

vbtree::BTreePage page(config);
std::vector<std::uint8_t> cell = {/* 已编码的 Cell 字节 */};
auto inserted = page.insertCell(0, cell);

page.defragment();
page.eraseCell(0);
page.validate();
```

`BTreePage` 只管理通用 Cell 字节，因此适用于表叶、索引叶、表内部页和
索引内部页的原始 Cell。Cell 的逻辑顺序由指针数组索引维护，物理顺序
不受索引约束。

页镜像不存储 Cell 长度。新建页会随插入维护长度缓存；重新打开已有页
时，若需要删除 Cell、碎片整理或执行完整重叠检查，应把 Cell 长度列表
传给构造函数：

```cpp
std::vector<std::uint8_t> image = /* 页镜像 */;
std::vector<std::uint32_t> cellSizes = /* 每个指针对应的 Cell 长度 */;
vbtree::BTreePage reopened(std::move(image), config, cellSizes);
```

### 插入与碎片整理

`insertCell()` 先尝试首个可容纳 Cell 的 Freeblock，再尝试
`contentStart` 前方的连续未分配区。若两者都不可用，但
`unallocated + freeblocks + fragmented` 的总空闲字节仍足够容纳
Cell 加 2 字节指针，则调用 `defragment()`：按逻辑顺序复制全部 Cell
到页尾，指针数组重新紧密排列，Freeblock 链和碎片计数清零。

当 Freeblock 切分后剩余 1-3 字节时，该尾部计入
Fragmented Free Bytes；剩余 4 字节以上则保留为 Freeblock。删除区域
会按偏移插入链表，并与左右紧邻 Freeblock 合并。碎片计数保持为
页内容区中不属于 Cell 或 Freeblock 的字节数。

`validate()` 会检查：

- 页头、指针数组和内容区边界；
- Cell 指针范围及重复/重叠；
- Freeblock 链的偏移升序、非相邻和最小 4 字节约束；
- 已知 Cell 长度时的完整覆盖关系；
- Fragmented Free Bytes 与物理空洞的精确一致性。

## 表叶 Cell 与溢出链

`calculatePayloadLayout()` 按 SQLite 规则确定本地载荷：

```text
minLocal = ((usableSize - 12) * 32 / 255) - 23

表叶:
maxLocal = usableSize - 35

索引叶:
maxLocal = ((usableSize - 12) * 64 / 255) - 23
```

当 `payloadSize > maxLocal`：

```text
local = minLocal + (payloadSize - minLocal) % (usableSize - 4)
if local > maxLocal: local = minLocal
```

表叶 Cell 的字节布局为：

```text
payloadSize varint | rowid varint | 本地载荷 | [4 字节首页号]
```

仅当存在溢出载荷时追加首页号。每个 Overflow 页为：

```text
4 字节下一页号（大端，0 表示链尾） | usableSize - 4 字节载荷
```

`LeafTablePage` 提供记录级接口：

```cpp
vbtree::MemoryPageStore store(512);
vbtree::LeafTablePage page(config, &store);

std::vector<std::uint8_t> payload = /* 任意长度 */;
page.insert(0, 42, payload);

auto record = page.record(0);
page.defragment();
page.erase(0);
```

溢出写入会在页内插入失败时回滚已分配页。删除记录前先完整校验链长度与
环，再释放整条链，避免部分回收。`MemoryPageStore` 会复用已释放页，
每次分配前清零整页。

## 错误处理

所有异常均继承自 `vbtree::PageError`：

- `PageCorruption`：页结构、Cell 布局、Freeblock 链或溢出链损坏；
- `PageCapacityError`：单个页无法容纳 Cell 或 Cell 加指针；
- `OverflowError`：溢出页缺失、链成环、长度不匹配或页号空间耗尽。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试套件包括：

- 8/12 字节页头解析与 `65536 -> 0` 边界；
- Freeblock 偏移有序插入、左右相邻合并；
- 1-3 字节碎片计数与由碎片整理触发的插入；
- 多页尺寸极限填满；
- 数千次随机删插后逐字节比对；
- 多页及跨多条溢出链的分配、读取、环检测和回收复用；
- 页镜像重新打开后的 Cell 零字节一致性。

默认构建启用 `-Wall -Wextra -Wpedantic`；实现已在
AddressSanitizer/UBSan 下通过全部测试。
