# tss-megaflow — C++17 Tuple Space Search 分类与安全 Megaflow 掩码推导库

面向软件定义虚拟交换机（OVS dpif/classifier 风格）转发面的可嵌入库：
在微秒级完成携带任意通配掩码与优先级的 OpenFlow 风格规则匹配，并在慢路径
命中后推导出**可证明安全且最小充分**的 Megaflow 通配掩码，杜绝“高优精确
规则被宽泛缓存掩码遮蔽”的越权放行。仅依赖 C++17 标准库，头文件即可嵌入
（`#include <tss/tss.hpp>`），同时提供静态库目标 `tss`。

## 能力对应

- **掩码指纹自动归组（Tuple）**：以完整 128 位掩码指纹为键，把规则自动
  归入多个独立掩码子表；每个子表内以 `key & mask` 为哈希键建桶。内置
  IPv4 五元组布局适配器（源/目的 IP、协议、源/目的端口，共 104 位），
  也可直接使用通用 `tss::Bits128` 位向量表达任意字段与任意非连续通配掩码。
- **优先级降序扫描 + 早停剪枝**：子表按“表内当前最高优先级”降序排列；
  扫描到每个子表前，若已命中最佳规则优先级 `best.priority` 不小于剩余
  未扫描子表的最高优先级（即当前子表 `maxPriority`），立即终止。
  `tss::LookupTrace` 记录每个子表的扫描/命中/剪枝明细。
  同优先级裁决采用 TSS 扫描顺序（子表优先级序、表内插入序）先命中者胜，
  这与早停条件在语义上严格一致；随机对拍使用全局唯一优先级。
- **安全 Megaflow 掩码推导 + Staged/Prefix Trie Pruning 轨迹**：
  1. 赢家规则自身掩码位必须全部保留（保证赢家对缓存区内所有包仍匹配）；
  2. 对每条严格更高优先级规则 H，计算判别位集合
     `D_H = (packet XOR H.key) & H.mask`（非空，否则 H 才是赢家）；
  3. 沿 MSB→LSB 位级前缀 Trie 逐层游走：活跃高优规则在某个受约束位上
     与报文首次不同，就把该**逐位暂存掩码**（单 bit）并入 Mega 掩码并
     剪枝该规则分支；每一步写入 `tss::StageRecord` / `tss::StagedLevel`；
  4. 冗余消除（逐位尝试摘除，证明仍成立才删除）得到包含极小掩码；
  5. 候选位空间 ≤ 阈值时（默认小空间自动、`exactMinimum=true` 可放宽到
     16 位）枚举全部子集求**基数最小**掩码，并置 `exactMinimum=true`。
  安全判据 `megaflowProofHolds`：`M ⊇ winner.mask` 且对每个高优 blocker
  `M & D_H != 0`。该条件与“缓存区内任意报文的线性分类结果仍为赢家”
  等价（测试用穷举区域枚举独立验证）。
- **动态增删 + 原子版本可见性**：`tss::TssClassifier` 在暂存表上
  `addRule`（id 为 0 自动分配）/`removeRule`/`removeRuleByTag`/
  `clearStagedRules`，`publish()` 构建不可变 `tss::TssSnapshot` 并通过
  C++17 原子 `shared_ptr` load/store 切换；读者 `snapshot()` 可无锁获取
  并以 `shared_ptr` 钉住任意旧版本（RCU 式），写者串行化、读者并发安全。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/tss_demo          # 端到端演示：遮蔽场景 + 暂存轨迹 + 版本切换
```

所有库与测试目标均以
`-Wall -Wextra -Wconversion -Werror`（另加 `-Wpedantic -Wshadow`）编译，
在 GCC 15 / CMake 4 下零警告通过；并经 `-fsanitize=address,undefined`
构建运行全部测试无诊断。

## 快速上手

```cpp
#include <tss/tss.hpp>
using namespace tss;

TssClassifier cl;
Rule high;                         // 高优精确 DROP：10.0.0.1
high.id = 1; high.priority = 100; high.action = 1;
high.key  = encodeFiveTuple(FiveTuple{0x0A000001u, 0x08080808u, 6, 1234, 80});
high.mask = encodeFiveTupleMask(FiveTupleMask{});
Rule low;                          // 低优全通配 ALLOW
low.id = 2; low.priority = 10; low.action = 0;
low.mask = encodeFiveTupleMask(FiveTupleMask{0, 0, 0, 0, 0});
cl.addRule(high);
cl.addRule(low);
cl.publish();

Bits128 pkt = encodeFiveTuple(FiveTuple{0x0A000002u, 0x08080808u, 6, 1234, 80});
const Rule* best = cl.lookup(pkt);            // -> id=2 ALLOW

MegaflowResult mf = cl.deriveMegaflow(pkt, MegaflowOptions{true, 20});
// mf.mask 仅保留 1 个判别位（10.0.0.1 与 10.0.0.2 的首个差异位）；
// mf.stages 记录高优规则被 Trie 剪枝的逐位暂存证据；
// cl.snapshot()->verifyMegaflow(mf) 给出 safe / inclusionMinimal。
```

直接嵌入：把 `include/` 加入包含路径即可；库实现全部内联于
`include/tss/tss.hpp`（命名空间级函数均为 `inline`），多 TU 包含不会
产生重复符号；也可链接 CMake 静态目标 `tss`（`src/tss.cpp` 为校验性 TU）。

## 验证套件（CTest）

- `tss_crosscheck` — 掩码指纹分组、子表降序与早停明细；400 组随机规则集
  ×120 随机报文与两套独立线性全表 oracle 对拍（约 21 万断言）；
  5000 规则/4704 子表规模冒烟。
- `tss_shadow` — 重叠优先级遮蔽防穿透：真实五元组场景（10.0.0.1 DROP vs
  10.0.0.2 ALLOW）断言派生掩码保留判别位、高优报文落在缓存区外、
  区域穷举无穿透，并演示“仅用赢家掩码”的朴素缓存确实会被遮蔽。
- `tss_minimality` — 500 组 3–7 位随机空间：独立穷举全部掩码×区域报文
  求全局最小基数，与库精确推导结果逐例比对；默认暂存结果验证安全且
  包含极小；逐条摘除保留位证明不可或缺；专门验证暂存位冗余消除。
- `tss_versioning` — 版本单调递增、旧快照钉住可用、upsert/删除/标签删除、
  自动 id 防碰撞，以及 1 写 2 读并发发布压力下快照与线性 oracle 一致。
- `tss_demo` — 可运行的端到端叙事与内置不变量断言。

## 目录

- `include/tss/tss.hpp` — 全部公共 API 与实现（位向量、五元组适配、
  `TssSnapshot` 索引/查找/推导/校验、`TssClassifier` 版本化门面）。
- `src/tss.cpp` — 库翻译单元（严格警告下校验头文件）。
- `tests/` — 四套验证程序与共享断言/穷举工具 `tss_test_util.hpp`。
- `examples/demo.cpp` — 演示程序。

## 安全模型边界

本库保证的是**规则身份稳定**的 Megaflow：缓存区内每个报文的 TSS 最优规则
与推导赢家相同（从而动作一致）。推导只把严格更高优先级规则列为 blocker；
同优先级重叠规则按文档化的扫描顺序裁决，生产配置建议为重叠规则分配互不
相同的优先级（OpenFlow 实践）。位宽固定 128，足以覆盖标准五元组及常见
扩展字段；需要更宽键时可按 `Bits128` 的同样模式实例化更宽位向量。
