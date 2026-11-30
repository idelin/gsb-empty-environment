# ext4 Extent Tree Engine

零外部依赖、可嵌入的 C++17 ext4 extent 树实现，头文件位于
`include/ext4_extent_tree.hpp`。它面向用户态文件系统引擎与离线镜像驱动，
负责 ext4 extent 磁盘结构编解码、逻辑块查询、预分配、未写入区段初始化、
树分裂/增高、空洞打孔以及镜像块导入导出。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试目标使用以下严格选项编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

CMake 对外提供 `ext4_extent_tree` / `ext4::extent_tree` 两个 INTERFACE
目标；直接包含头文件也可使用。

## 磁盘格式

`ext4_extent_header`、`ext4_extent_idx`、`ext4_extent` 均按 12 字节 ext4
磁盘布局编解码，所有多字节字段显式按小端读写：

- Header magic 固定为 `0xF30A`。
- `ee_start_hi:ee_start_lo` 拼成完整 48 位物理块号。
- `ei_leaf_hi:ei_leaf_lo` 拼成完整 48 位元数据块号。
- `ee_len <= 32768` 表示 initialized 区段，长度上限 32768。
- `ee_len > 32768` 表示 unwritten 区段，实际长度为
  `ee_len - 32768`，上限 32767。

对应 API：

```cpp
std::array<std::uint8_t, 12> ext4::encode_extent_header(header);
bool ext4::decode_extent_header(raw, size, header);
std::array<std::uint8_t, 12> ext4::encode_extent_index(index);
bool ext4::decode_extent_index(raw, size, index);
std::array<std::uint8_t, 12> ext4::encode_extent(extent);
bool ext4::decode_extent(raw, size, extent);
```

编码函数在区段长度或 48 位块范围非法时抛出
`std::invalid_argument`；解码函数返回 `false`。

## 树模型

`ext4::ExtentTree` 内部维护有序、无重叠、已规范化的 extent 集合，并在每次
事务提交时自底向上重建磁盘形状：

- 根节点固定表示在 60 字节 inode `i_block` 内，最多 4 项，`eh_max = 4`。
- 外部分配节点容量为 `(block_size - 12) / 12`，例如 4096 字节块为 340。
- 根叶节点超过 4 项时分裂为两个外部叶节点并增加树高。
- 上层节点按外部块容量继续分组，直到根节点可容纳全部索引项。
- 每个索引键等于对应子节点覆盖的第一个逻辑块，所有键严格递增。
- 空叶/索引节点不会被保留；替换树时旧外部节点通过释放回调回收。

元数据块分配通过 `Config` 注入：

```cpp
ext4::ExtentTree tree(ext4::ExtentTree::Config{
    4096,
    [] { return allocate_metadata_block(); },
    [](std::uint64_t block) { release_metadata_block(block); }});
```

若未提供分配器，引擎使用单调递增的合成块号，便于纯内存测试。若不提供
释放回调，元数据块不会被回收。

## 区间操作

```cpp
ext4::ExtentTree tree;

// 在逻辑块 [100, 110) 预分配 10 个 unwritten 块，物理块从 5000 开始。
ext4::Status status = tree.preallocate(100, 10, 5000);

// 查询包含逻辑块 107 的完整 extent。
std::optional<ext4::Extent> extent = tree.lookup(107);

// 查询区间并与边界裁切，空洞不出现在结果中。
std::vector<ext4::Extent> pieces = tree.lookup_range(101, 8);

// 初始化中间 3 个块：自动形成
// [100,103) unwritten + [103,106) initialized + [106,110) unwritten。
std::uint64_t converted = 0;
status = tree.initialize(103, 3, &converted);

// 打孔并取得逻辑顺序的物理释放区间。
auto punched = tree.punch_hole(105, 2);
std::uint64_t freed = punched.released_block_count();
```

规范化规则：

- 超过未写入上限的预分配请求自动切分为多个 extent。
- 相邻且物理连续、状态相同、合并后不超上限的区段自动合并。
- 初始化操作只把命中的 unwritten 区段转为 initialized；空洞保持空洞。
- `punch_hole` 可跨叶节点裁切；返回值中的每个 `PhysicalRange` 对应一个
  命中 extent 的释放片段，按逻辑顺序排列。
- 所有修改都先在候选 extent 集合上规范化，树分配失败时回滚集合。

## 镜像导入导出

- `inode_block()` 返回 60 字节根节点镜像。
- `external_blocks()` 返回所有外部元数据块的 `BlockImage`。
- `load_inode_block(inode, reader)` 通过块读取回调递归装载整棵树。
- `snapshot_nodes()` 暴露只读节点视图，便于诊断。
- `validate(&error)` 校验节点容量、深度、索引键、48 位地址、区段长度、
  跨节点有序性、空节点回收状态以及树与规范区段集合的一致性。

## 测试覆盖

`tests/ext4_extent_tree_test.cpp` 覆盖：

- 小端磁盘字段与 48 位物理地址高位非零的编解码。
- initialized 32768 / unwritten 32767 边界和 `0x8000` 复用语义。
- unwritten 中间子区间三分拆及边界/全量初始化后的自动合并。
- 根节点满后树高从 0 增至 1，以及更小块大小下的多级树增长。
- 跨多个叶节点的打孔、物理块归还和空节点回收。
- 镜像根/外部块回读后的全树不变量校验。
