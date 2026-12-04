# Masstree C++17 索引库

一个无第三方依赖、可嵌入存储引擎的 Masstree 风格并发索引实现。键为任意二进制字节串
（可包含 `NUL`），值类型由模板参数 `V` 指定；核心实现是头文件
`include/masstree/masstree.hpp`。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

CMake 已为库和测试启用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

也可以直接编译测试：

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -O2 -pthread \
  -Iinclude tests/masstree_test.cpp -o masstree_test
./masstree_test
```

## 快速使用

```cpp
#include "masstree/masstree.hpp"

masstree::Masstree<int> index;

index.put("https://example.com/a", 1);
index.put(std::string("url\0with-nul", 12), 2);

if (auto value = index.get("https://example.com/a")) {
    assert(*value == 1);
}

// [lower, upper)，按无符号字节序比较
for (const auto& [key, value] :
     index.scan_range("https://example.com/", "https://example.com/~")) {
    (void)key;
    (void)value;
}

for (const auto& [key, value] : index.scan_prefix("https://example.com/")) {
    (void)key;
    (void)value;
}

index.erase("https://example.com/a");
```

## 实现要点

- **8 字节 Trie 切分**：每层把剩余键的前 1–8 字节按大端序装入 `uint64_t ikey`，
  短块高位对齐，并额外保存块长度 `len`；层内排序键为 `(ikey, len)`。
- **Border Node**：固定 16 个物理槽，`uint64_t permutation` 用每 4 bit 保存一个
  逻辑排名到物理槽的映射。插入、删除和分裂只更新打包排列，不搬移槽数组。
- **三种键状态**：
  - 键在当前块结束：直接保存值；
  - 当前 8 字节 `ikey` 相同但仍有剩余后缀：保存 `Key Suffix`；
  - 多个后缀键碰撞：创建下层 B+ 树根，并用 `LayerPointer` 指向 `LayerState::root`。
  同一组还可保存段末前缀键，因此 `abc` 与 `abcdefgh123`、`prefix` 与
  `prefix-24000` 这类前缀包含关系可以共存。
- **Interior Node**：高扇出 B+ 内部节点保存 15 个分隔键和 16 个子指针；Border 或
  Interior 满后分裂，并沿持有锁的路径向上传播分隔键和新兄弟。层根分裂时通过原子
  root 指针替换为新的 Interior 根。
- **并发协议**：每个节点有原子版本字和细粒度自旋锁。版本字包含
  `splitting`、`inserting`、`deleted`、`vinsert`、`vsplit` 状态/事件位。
  读路径无锁读取版本、节点快照和版本后校验；遇到忙位或版本变化自动重试。写路径沿
  根到叶持有节点自旋锁，修改前设置 `inserting`/`splitting`，提交时推进版本并记录
  `vinsert`/`vsplit`。Border/Interior 分裂时维护原子 `prev`/`next` 同层兄弟链。
- **内存与快照**：槽内 `Entry` 一经发布不可变，值和 Entry 通过
  `shared_ptr`/原子共享指针操作发布；读线程持有快照即可安全访问字符串和值。所有节点
  由 `Masstree` 统一持有，析构时释放。

## 测试覆盖

`tests/masstree_test.cpp` 包含：

- 基础 `put/get/update/erase`、空键和含 `NUL`/高位字节的变长键；
- `abc`、`abcdefgh`、`abcdefgh123` 及 128 字节公共前缀的多层 Trie 与前缀包含；
- 20,000 个随机二进制键与 `std::map<std::string, int>` 的全量有序差分；
- 随机区间、前缀扫描和删除后的差分；
- 12 个写线程、6 个读线程和 2 个扫描线程并发插入 96,000 个双族键，强制多层碰撞、
  Border/Interior 分裂和乐观读重试；结束后与 `std::map` 全量及 200 个区间校验。

重复运行压力测试、AddressSanitizer/UBSan 和 ThreadSanitizer 缩小冒烟均通过。

## 线程安全边界

多个线程可以并发调用 `put`、`get`、`erase` 和扫描。销毁 `Masstree` 时必须确保所有
线程已经停止访问；这与大多数嵌入式索引容器的生命周期约定一致。
