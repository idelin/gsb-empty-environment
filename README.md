# CHERI Concentrate 128 capability arbiter

一个仅依赖 C++17 标准库的可嵌入能力仲裁库，面向硬件安全仿真器。它实现
CHERI Concentrate 128 位能力字的压缩边界编解码、可表示窗口检查、单调派生
以及密封域切换保护。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

主要交付物：

- `include/cheri/concentrate.h`：公共 API
- `src/concentrate.cpp`：编解码与仲裁实现
- `tests/concentrate_tests.cpp`：无第三方依赖的单元测试

## 能力模型

`cheri::Capability` 包含 1 位有效标签、64 位地址、16 位权限位图、otype、
密封状态，以及 `CompressedBounds { IE, E, B, T }`。边界参数为：

- `MW = 14`，`B` 与 `T` 为 14 位逻辑尾数
- `EW = 6`，`E` 为有效对齐指数，范围 `0..52`
- `IE=1` 时使用内部指数格式，低 3 位尾数属于指数编码并解码为零

硬件若只保存 `T[11:0]`，可用公开的 `DecodedBounds::l_carry` 和 `B` 的
高位重建 `T[13:12]`；本模型为了便于仿真器直接构造能力字而保存完整逻辑
`T[13:0]`。

## 解码规则

对地址 `a`、指数 `E`、尾数 `B/T`，先计算：

```text
A = (a >> E) & 0x3fff
R = (B - 2^12) & 0x3fff
```

`c_b`、`c_t` 按 Concentrate 的 `A < R` / `B < R` / `T < R` 表得到 `-1/0/+1`。
随后由当前地址的 `a >> (E + 14)` 高位加上 `c_b/c_t`，再插入 `B/T`，得到
精确的 65 位 `[base, top)`；`top == 2^64` 用 `Address65::carry` 表示。
解码结果同时给出 `l_carry`、`c_b`、`c_t` 和畸形标志。

可表示窗口按 Concentrate 的 `R` 规则构造：

```text
M = 2^(E + 14)
B_rep = base - M/4
T_rep = B_rep + M
```

窗口为循环地址空间中的半开区间 `[B_rep, T_rep)`；`E >= 50` 时覆盖完整
64 位地址空间。指向能力实际边界之外但仍在可表示窗口内的地址派生会保留
标签，越出 `[B_rep, T_rep)` 则清除标签。

## 仲裁语义

- `CSetBounds`：要求未密封、标签有效且具有 `perm::SetBounds`；请求区间
  必须已落在父区间内。编码器选择最精确的可表示外扩区间，外扩结果仍必须
  落在父能力内，否则拒绝并清标签。结果地址为新下界。
- `CSetBoundsExact`：除上述检查外，要求两个端点精确可表示；否则返回
  `NotExact` 或 `UnrepresentableBounds`。
- `CAndPerm`：只接受 `source.permissions` 的子集；任何新增权限位都会失败
  并清除输出标签。
- `CSeal/CUnseal`：要求标签、未密封状态和相应 `Seal/Unseal` 权限；Unseal
  必须与密封能力的 otype 精确匹配。密封能力不能被直接读写、改界或改权限。
- `CSealSentry`：只接受仅含 `Execute|Invoke` 权限的代码能力，并要求密钥
  otype 精确等于 `kOtypeSentry`。
- `CInvoke`：只接受密封且 otype 精确为哨兵类型、具有 `Execute|Invoke`、
  且不携带数据权限的能力。数据能力即使被错误地赋予哨兵 otype 也不能被
  调用，返回值仅是入口地址，不解封或泄漏能力内容。
- `can_access`：密封能力一律不可直接访问；访问还必须满足权限和实际边界。

失败操作返回 `Result{ok=false, capability.tag=false, error}`，源能力不被
原地修改。

## 使用示例

```cpp
#include "cheri/concentrate.h"

using namespace cheri;

auto root = CapabilityArbiter::make_root(
    0x4000, Address65::from_u64(0x3000),
    Address65::from_u64(0x5000), perm::All);

auto child = CSetBounds(
    root, Address65::from_u64(0x3201),
    Address65::from_u64(0x4500));
if (!child.ok) {
    // child.capability.tag 已清零，child.error 给出原因
}
```

## 测试覆盖

单元测试覆盖：

- 跨窗口 `c_b/c_t` 进位还原与 `L_carry`
- `top == 2^64` 的 65 位边界
- 地址算术在可表示窗口内保留标签、越界清标签
- `CSetBounds` 向外对齐仍受父区间约束
- `CSetBoundsExact` 对不可精确表示边界的拒绝
- `CAndPerm` 非单调扩权拒绝
- 密封后改界/改权限拒绝、otype 精确匹配
- 数据能力冒充 sentry、用哨兵绕过密封私钥读取的攻击
