# GiST C++17 通用索引引擎

这是一个零外部依赖、头文件优先的 GiST（Generalized Search Tree）索引引擎，
并内置两套 Operator Class：

- `gist::IntervalOpClass`：整数闭开区间 `[low, high)`，支持 `&&`、`@>`、`<@`、
  `<<` 与离散区间距离 KNN。
- `gist::RdTreeOpClass<Bits>` / `gist::RdTreeOpClass64` /
  `gist::RdTreeOpClass128`：定长签名位图 RD-Tree，以按位或为 `Union`、
  新增置位位数（汉明权重增量）为 `Penalty`，支持集合超集、交集和覆盖缺口 KNN。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# 也可以直接运行差分测试
./build/gist_differential_tests
```

CMake 目标 `gist` 是 `INTERFACE` 库，编译参数包含：

```text
-Wall -Wextra -Wconversion -Werror -Wpedantic
```

当前环境使用 GCC 15 与 C++17 已验证零告警；`ctest` 全部通过。测试使用
`std::multiset` 暴力线性扫描作为真值，覆盖约 1.7 万次随机增删、多种页容量、
四类区间查询、两类位图查询、分裂边界、逐次删除重整和 KNN 距离序列，
合计约 48 万项断言；另在临时压力程序中完成 2.5 万次“每次操作后校验整树”。

## 目录

- `include/gist/gist_core.hpp`：`Entry`、`SplitPlan`、`SearchStrategy`、
  `KnnResult` 等核心类型。
- `include/gist/gist_engine.hpp`：`Gist<OpClass>` 通用树维护与扫描算法。
- `include/gist/interval_opclass.hpp`：整数闭开区间算子类。
- `include/gist/rdtree_opclass.hpp`：定长位图 RD-Tree 算子类。
- `include/gist/gist.hpp`：一次性包含引擎和两个内置算子类。
- `tests/differential_test.cpp`：随机差分、边界和 KNN 测试。

## 接入方式

```cpp
#include <gist/gist.hpp>

using Tree = gist::Gist<gist::IntervalOpClass>;
Tree tree(/* page_capacity = */ 8);

tree.insert(gist::Interval{0, 10});
auto rows = tree.search(gist::IntervalQuery::overlap(gist::Interval{5, 15}));
auto nearest = tree.nearest(
    gist::IntervalQuery::nearest(gist::Interval::point(7)), /* k = */ 5);

if (!tree.validate().ok) {
  for (const std::string& error : tree.validate().errors) {
    // 索引层可记录/恢复；当前实现保证正常 API 序列下校验通过。
  }
}
```

CMake 中链接已有的 `gist` 目标即可获得 `include/` 路径和严格编译选项。

## Operator Class 契约

新算子类只需提供以下静态类型和方法：

```cpp
struct MyOpClass {
  using Key = ...;
  using Predicate = ...;
  using Query = ...;
  using PenaltyValue = ...;
  using DistanceValue = ...;

  static Predicate Compress(const Key& key);
  static Key Decompress(const Predicate& predicate);

  static bool Consistent(const Predicate& entry_predicate,
                        const Query& query,
                        gist::SearchStrategy strategy);
  static bool ContainsKey(const Predicate& predicate, const Key& key);
  static Predicate Union(const std::vector<Predicate>& predicates);
  static PenaltyValue Penalty(const Predicate& existing,
                              const Predicate& added);
  static DistanceValue Distance(const Predicate& entry_predicate,
                                const Query& query);
  static gist::SplitPlan<Predicate> PickSplit(
      const std::vector<gist::Entry<Key, Predicate>>& entries);
};
```

`ContainsKey` 用于删除时沿可能包含目标键的子树定位；两个内置类均已实现。

## 树维护语义

- 插入从根开始，在内部页选择 `Penalty(existing_predicate, new_predicate)`
  最小的子页；代价相同时优先条目较少的子页，保证确定性。
- 页条目数超过 `page_capacity` 时调用 `PickSplit`，把满页条目划分为左右组，
  并使用算子类返回的两个 `Union` 父谓词。根分裂时新建内部根，树高增加。
- 递归返回后重算受影响父条目；只有子树聚合谓词确实变化时才继续向上传播。
- 删除先通过 `ContainsKey` 定位叶子和完整路径，再自底向上收缩 `Union` 边界。
- 子页低于 `min_entries = (page_capacity + 1) / 2` 时，与相邻兄弟合并；
  合并后超过容量则再次调用 `PickSplit`。一元父页会坍缩为子页，根的一元链
  也会在删除结束后归一化。
- `validate()` 检查可达性、容量、叶子/内部指针、条目计数以及每个内部父谓词
  是否等于其子页全部条目的 `Union`。

## KNN 扫描

`nearest(query, k)` 使用最小优先队列：

- 内部页条目以 `Distance(parent_predicate, query)` 作为子树距离下界入队。
- 叶子条目以精确键谓词距离入队并按弹出顺序输出。
- 队列键保证任意未展开后代的真实距离不小于当前队首，因此输出距离序列有序。

区间距离采用整数集合距离：相交为 `0`；相邻半开区间
`[0,3)` 与 `[3,6)` 的距离为 `1`。RD-Tree 的 KNN 代价定义为查询签名中未被
条目/OR 边界覆盖的位数；对叶子即缺失签名位数，对内部 OR 谓词是合法下界。

## 查询谓词的保守性

内部页谓词是子树的 `Union` 边界，可能比任一真实键更宽。因此引擎在内部页使用
`SearchStrategy::InternalFilter` 做保守裁剪，在叶子页使用
`SearchStrategy::LeafFilter` 执行精确算子。例如区间 `<@` 在内部页按
“边界与查询区间相交”判断可能匹配，在叶子页才要求完整包含；`<<` 在内部页
使用 `low < query.low` 的必要条件，叶子页使用 `high <= query.low`。

当前实现是可直接嵌入进程内数据库索引层的内存页式引擎；节点 ID 即页标识，
后续可把 `Gist::Node` 存储适配到缓冲池/持久化页，而无需修改算子类和树算法。
