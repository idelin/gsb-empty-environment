# OLC ART

零外部依赖、可嵌入的 C++17 自适应基数树（Adaptive Radix Tree, ART）并发索引。
实现包含四类动态节点、任意长度路径压缩、任意二进制变长键、每节点 OLC
版本锁、基于 Epoch 的延迟回收（EBR）以及可并发恢复的字典序范围扫描。

## 特性

- `Node4` / `Node16` / `Node48` / `Node256` 自动扩容与删除缩容。
- `Node4` / `Node16` 保持有序字节数组；`Node48` 维护 256 字节
  `child_index[256]` 映射；`Node256` 使用直接寻址。
- 路径前缀使用 `std::string` 保存，长度不受内联宽度限制；叶节点始终保存
  完整键，读取时进行完整键比较。
- 键为 `std::string_view`/`std::string`，可以包含 `\0`、`0xFF` 或任意字节；
  空键、严格前缀键（如 `"app"` 与 `"apple"`）可共存。
- 每节点 `std::atomic<uint64_t>` 版本号：
  - bit 0：写锁；
  - bit 1：`obsolete`（该节点版本已被替换）；
  - 高 62 位：版本计数。
- 读路径只对节点版本号做原子读，不修改节点版本；版本变化、加锁或
  `obsolete` 置位时安全重启。
- 写路径自顶向下锁父节点/子节点，使用路径复制（path copying）发布新版本；
  被替换节点标 `obsolete` 后交给 EBR，在所有可能持有旧指针的读者退出后再释放。
- `Scan(start, end)` 返回按无符号字节字典序排列的结果；冲突时从上次已输出键
  之后重新续扫，避免丢键和重复键。

## 使用

库是单头文件形式，只需包含：

```cpp
#include "art.hpp"
```

CMake 嵌入：

```cmake
add_subdirectory(path/to/olc-art)
target_link_libraries(your_target PRIVATE art::art)
```

### 基本 API

```cpp
#include "art.hpp"
#include <cassert>
#include <string>

int main() {
  art::AdaptiveRadixTree<std::string> index;

  assert(index.Insert("app", "v1"));       // true: 新键
  assert(index.Insert("apple", "v2"));     // true: 严格前缀键可共存
  assert(!index.Insert("app", "v3"));      // false: 已存在，已更新值

  auto value = index.Get("app");           // std::optional<std::string>
  assert(value && *value == "v3");

  assert(index.Update("apple", "v4"));     // 仅更新已存在的键
  assert(index.Erase("app"));
  assert(index.Contains("apple"));

  auto all = index.Scan();                 // 全部键，按字节字典序
}
```

二进制键：

```cpp
const char key[] = {'a', '\0', 'b'};
index.Insert(key, sizeof(key), std::string("value"));

std::string out;
assert(index.Get(key, sizeof(key), &out));
```

### 返回值约定

- `Insert` / `Put`：新键插入返回 `true`；键已存在时更新值并返回 `false`。
- `Upsert`：插入或更新，始终返回 `true`。
- `Update`：仅当键存在时更新并返回 `true`。
- `Get` / `Find`：指针版本返回 `true` 并写回值；`std::optional` 版本无值时
  返回 `std::nullopt`。
- `Erase` / `Remove` / `Delete`：删除成功返回 `true`。
- `Size` / `Empty`：并发环境下是近似快照，调用方 join 所有写线程后精确。

### 范围扫描

```cpp
// 默认 [start, end] 闭区间；end 传入空串表示无上界。
auto rows = index.Scan("a", "z");

// 显式闭区间 / 半开区间。
auto inclusive = index.ScanInclusive("a", "z");
auto exclusive = index.ScanExclusive("a", "z");

// 前缀扫描 [prefix, prefix 的字典序后继)。
auto prefixed = index.ScanPrefix("app");

// 流式扫描；回调返回 false 可提前终止。
bool completed = index.Scan("a", "z",
    [](const std::string& key, const std::string& value) {
      // ...
      return true;
    });
```

`Scan(start, end)` 中 `end.empty()` 表示无上界，这是为了支持常见的
`Scan("", "")` 全表扫描。若确实需要把空键作为一个有限上界，可使用
`ScanBounded(start, std::optional<std::string_view>(end), inclusive)`；
传入 `std::nullopt` 才表示无上界。

并发写导致扫描节点版本变化时，扫描会从根重启并跳过 `<= last_emitted_key`
的键；因此已输出键不会重复，持续存在的后续键不会丢失。连续冲突超过阈值后，
扫描改用当前不可变根快照完成一次线性化遍历，避免高写入负载下饥饿。

## 并发模型

1. 读者在 EBR guard 内加载根指针；对每个节点先读版本，再读不可变字段，
   最后重读版本。若版本变化、写锁位或 `obsolete` 位出现，立即重启。
2. 写者通过根版本锁进入，随后自顶向下锁路径节点。节点内容在发布后不再修改；
   修改通过构造新节点并原子发布新根完成。
3. 被替换路径上的所有旧节点在根发布后标记 `obsolete`，并送入 EBR。
4. EBR 使用线程本地 epoch 槽位；回收器推进全局 epoch，并只释放
   `retire_epoch < 最小活跃读者 epoch` 的节点。

`Validate()` 与 `DebugStats()` 用于离线结构检查：验证节点容量、字节排序、
`Node48` 索引映射、叶节点完整键、根到叶路径以及键数量。不要在并发写期间
依赖其返回值为稳定快照。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试显式使用严格选项：

```sh
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude tests/test_art.cpp -pthread -o art_tests
./art_tests
```

测试覆盖：

- 含 `\0` / `0xFF` 的二进制键，空键与严格前缀键共存；
- `Node4 -> Node16 -> Node48 -> Node256` 扩容和反向缩容；
- 超长前缀部分匹配分裂、删除后的路径合并；
- `Node48` 的 256 字节索引映射与所有节点容量/顺序不变量；
- 20,000 次随机操作与 `std::map` 对拍；
- 多线程并发插入、更新、删除、读取与范围扫描；
- ASan/UBSan、TSan 下的 EBR 回收与并发路径验证。

## 目录

- `include/art/olc_art.hpp`：完整单头文件实现；
- `include/art.hpp`、`include/art.h`、`art.hpp`、`olc_art.hpp`：便捷转发头；
- `tests/test_art.cpp`：功能、结构、对拍与并发压力测试；
- `CMakeLists.txt`：header-only 接口目标 `art::art` 与 CTest 集成。
