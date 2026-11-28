# page_btree

零外部依赖的 C++17 固定 4096 字节页 B+ 树存储库。树只通过抽象
`btree::PageStore` 读写整页缓冲，可直接嵌入自有 WAL、缓存层或文件系统。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试均以 `-Wall -Wextra -Wconversion -Werror` 编译。测试覆盖：

- 大、中、小变长键值混合插入及变长原位更新；
- 页内紧凑整理后继续写入、按编码字节量平衡分裂、多级分裂；
- 随机删除触发左右借键、兄弟合并、根页塌缩；
- 正向/反向范围迭代、`lowerBound`/`upperBound`；
- 原始页小端字段断言；
- `FilePageStore` 关闭后重新打开的一致性；
- 长随机模型的持续 `verify()` 与全量删除。

## 快速使用

```cpp
#include "btree/bplus_tree.hpp"

#include <iostream>

int main() {
    btree::MemoryPageStore store;
    btree::BPlusTree tree(store);

    tree.insert("user:1", "alice");
    tree.upsert("user:2", "bob");
    tree.update("user:1", "alice-updated");

    if (auto value = tree.get("user:1")) {
        std::cout << *value << '\n';
    }

    for (auto it = tree.lowerBound("user:"); it != tree.end(); ++it) {
        std::cout << it->first << " = " << it->second << '\n';
    }
    for (auto it = tree.rbegin(); it != tree.rend(); ++it) {
        std::cout << it->first << '\n';
    }

    std::string error;
    if (!tree.verify(&error)) {
        std::cerr << "corrupt tree: " << error << '\n';
    }
}
```

持久化只需换用文件页存储：

```cpp
btree::FilePageStore store("data.btree", /*truncate=*/false);
btree::BPlusTree tree(store);
tree.sync(); // flush metadata and PageStore
```

页 0 保留为树元数据页。`BPlusTree` 在空存储上自动初始化，在已有有效元数据时
自动恢复根页、树高、条目数和空闲页链。`PageStore::readPage` 对尚未写入的页
应返回全零页；`writePage` 写入更大的页号时应扩展存储。

## 公共接口

主要类型：

- `btree::PageStore`：`readPage`、`writePage`、`pageCount`、`sync`。
- `btree::MemoryPageStore`：进程内页存储，适合测试与嵌入缓存。
- `btree::FilePageStore`：无外部依赖的整页二进制文件存储。
- `btree::BPlusTree`：支持唯一二进制键的 B+ 树。

`BPlusTree` 关键操作：

- `insert`：键不存在时插入；重复键返回 `false`。
- `update`：仅更新已存在键；不存在返回 `false`。
- `upsert` / `put`：插入或覆盖。
- `erase` / `remove`：删除，返回是否命中。
- `get`、`contains`、`find`、`lowerBound`、`upperBound`。
- `begin`/`end`、`rbegin`/`rend`、`last`。
- `size`、`height`、`rootPage`、`clear`、`sync`。
- `verify(std::string*)`：从 `PageStore` 重读原始页做全树自检。
- `stats()`：条目数、树高、叶/内部/空闲页数及叶页字节填充率。

键值均为任意二进制 `std::string`/`std::string_view`，允许 `NUL`。为保证页内
至少能容纳一个内部项并支持字节平衡分裂，单键上限为 2000 字节；单条叶记录
要求 `key.size() + value.size() <= 4024`。超出限制的写入返回 `false`，不会
破坏原值。

## 磁盘页格式

页大小固定 4096 字节。所有多字节整数均按**小端**显式写入/读取，不使用
`reinterpret_cast` 依赖结构体对齐。页 0 为元数据页；数据页类型为叶页或内部页。

### 数据页头（偏移 0..63）

| 偏移 | 类型 | 字段 |
|---:|---|---|
| 0 | u32 | 魔数 `0x31545042`，文件中字节为 `42 50 54 31` (`"BPT1"`) |
| 4 | u16 | 格式版本，当前为 1 |
| 6 | u8 | 页类型：1 元数据、2 叶、3 内部、4 空闲 |
| 7 | u8 | 标志，bit0 表示存在高键 |
| 8 | u16 | 页内条目数 |
| 10 | u16 | 保留 |
| 12 | u16 | `free_start`，低水位；槽位目录末端 |
| 14 | u16 | `free_end`，高水位；连续空闲区起点 |
| 16 | u16 | 碎片字节数，即页内不可达的旧负载空洞 |
| 18 | u16 | 页共享前缀长度 |
| 20 | u32 | 左兄弟页号；叶链双向 |
| 24 | u32 | 右兄弟页号；叶链双向 |
| 28 | u32 | 本页页号 |
| 32 | u16 | 高键总长度 |
| 34 | u16 | 高键后缀偏移 |
| 36 | u16 | 共享前缀字节偏移 |
| 38 | u16 | 保留 |
| 40 | u32 | 内部页最左子页；叶页为 0 |
| 44..63 | - | 保留，写零 |

槽位目录从偏移 64 开始，每项 8 字节：

| 槽内偏移 | 类型 | 字段 |
|---:|---|---|
| 0 | u16 | 条目负载偏移 |
| 2 | u16 | 键总长度 |
| 4 | u16 | 值长度；内部页固定为 4（右子页号） |
| 6 | u16 | 保留 |

条目负载为“键后缀 + 值（叶页）或 u32 右子页号（内部页）”。页内实际只存
`key.substr(prefix_len)`。新页/压缩页中，共享前缀字节、高键后缀、各条目
负载从页尾向前紧密摆放，`free_end` 指向最低负载地址。原位删除、原位缩小
值或搬移负载会留下空洞，计入 `fragmented_bytes`；此时 `free_end` 仍是
连续空闲区上界，空洞位于其上的负载区。整页重编码时重新提取页内最小键、
最大键及高键的公共前缀，重写全部后缀和槽位偏移，并把碎片清零。

叶页高键等于页内最大键。内部页布局为 `first_child + entries[]`：第 `i`
个条目保存“右子页最小键 = 父分隔键”和右子页号，最左子页覆盖更小的键。
因此任意子页满足 `左子高键 < 父分隔键 = 右子最小键`，整棵树键严格递增。

元数据页有效负载从偏移 64 开始：`root u32`、`next_page u32`、
`free_head u32`、`height u16`、保留 `u16`、`count u64`。空闲页通过数据页头
偏移 40 的 `next_free u32` 组成单链。

## 维护策略

- 中段插入先检查连续空闲区能否同时容纳新槽位与负载；足够时直接写入并移动
  槽位目录，不搬动其他负载。连续区不足但页内总可用字节（连续空闲 + 碎片）
  足够时整页压缩后写入；总空间仍不足才分裂。
- 值更新在新值不大于旧负载时原位覆盖，多余字节转为碎片；变大时若连续空闲
  够用则把新负载搬到高水位下方并留下旧值空洞；否则尝试整页压缩，仍放不下
  才分裂。
- 删除中间条目时移除槽位、保留负载空洞并增加碎片计数；删除最小/最大键、
  下溢合并/借键或页编码超限时走整页重编码/结构修复路径。
- 叶分裂对所有候选切点分别计算左右页编码字节数，选取两侧字节量最接近且
  都放得下的切点。内部页分裂同样按字节平衡，并正确提升分隔键。
- 非根页低于字节填充阈值（构造参数 `min_fill_bytes`，默认 1024）时，先尝试
  与相邻兄弟合并；合并放不下则按条目旋转借键。内部页旋转同步搬运最左子页
  和父分隔键。
- 根内部页只剩一个子页时循环塌缩，树高同步递减，旧根进入空闲页链。
- `verify()` 校验页头/槽位/负载边界不重叠、页内高键、父分隔键、全树严格
  有序、所有叶页深度一致、叶双向链表与中序遍历一致、计数一致和空闲页链。

## 目录

```text
include/btree/page_store.hpp     PageStore / 内存 / 文件存储
include/btree/bplus_tree.hpp     B+ 树与正反向迭代器
src/page_store.cpp
src/bplus_tree.cpp               Slotted Page 编解码与树算法
tests/test_bplus_tree.cpp
```
