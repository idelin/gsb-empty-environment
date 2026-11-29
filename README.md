# SELinux 二进制策略加载门禁核验库

纯头文件 C++17 库，用于在加载 SELinux 二进制策略（policy.30–policy.33）前做静态核验。无第三方依赖，核心接口位于 `include/selinux_guard/selinux_policy_guard.hpp`。

## 能力

- 校验 20 字节策略头：魔数 `0xf97cff8c`、`"SE Linux"` 标识、版本 30–33、已知配置位与边界。
- 解码 Object Classes、Common Permissions、Types、Type Attributes、Roles、Users、Booleans、AVTAB、条件规则和 `filename_trans`。
- 展开 ebitmap 与嵌套 Type Attribute，将规则中的源/目标 Attribute 还原为具体 Type 集合。
- 对 `AVTAB_ALLOWED`、`AVTAB_AUDITDENY`、`AVTAB_TYPE_TRANSITION`、`AVTAB_XPERMS_ALLOWED`（256-bit ioctl 位图）执行边界安全解析。
- 按指定布尔值或“所有条件分支都视为可达”的最坏情况分析 neverallow 断言，报告直接授权、Attribute 继承和条件分支隐藏放行。
- 默认检查 `security:setenforce`、`security:load_policy`、`process:ptrace` 的高危放行。
- 基于 `process:transition`、`file:entrypoint`、`file:execute` 与类型转换规则构建多跳域转换图，检出到达受保护域的非授权路径，以及起点域可写路径 entrypoint 文件的代码注入风险。

## 构建与测试

```sh
cmake -S . -B "$TMPDIR/selinux-guard-build" \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
cmake --build "$TMPDIR/selinux-guard-build" --parallel
ctest --test-dir "$TMPDIR/selinux-guard-build" --output-on-failure
```

库目标使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。测试为单文件自包含程序，不依赖外部 SELinux 工具或测试框架。

## 使用示例

```cpp
#include "selinux_guard/selinux_policy_guard.hpp"

using namespace selinux_guard;

auto parsed = Policy::parse(ByteView(policy_bytes));
if (!parsed) {
    // parsed.error().describe()
    return;
}
const Policy& policy = parsed.value();

NeverallowAssertion assertion{
    {"untrusted_app"}, {"init_t"}, "security", {"setenforce"}};

PolicyVerifier verifier(policy, BooleanConfiguration::worst_case());
NeverallowReport neverallow = verifier.check_neverallows({assertion});
HighRiskReport high_risk = verifier.check_high_risk();
DomainReport domains = verifier.analyze_domain_transitions(
    {"untrusted_app"}, {"init_t", "kernel_t"});
```

`BooleanConfiguration` 提供三种模式：

- `policy_default`：使用策略内布尔默认状态。
- `explicit_values({{"hidden_grant", true}})`：覆盖指定布尔值，未指定项回退到策略默认值。
- `worst_case()`：真/假分支均参与核验，适合加载前保守门禁。

## 边界与语义

- 所有整数按小端序读取；每个字符串、表项、AVTAB 记录、条件表达式和位图均在读取前检查剩余长度与数量上限。
- 类权限值同时兼容 0 基与 1 基编码；常规权限映射到 AVTAB 的 32-bit 掩码。
- `neverallow` 的 `"ioctl"`、`"xperm"`、`"*"` 会同时检查扩展权限；也可用 `"xperm:<driver>:<bit>"` 精确限定。
- 域转换边只有同时具备 `process:transition`、`file:entrypoint`、`file:execute` 证据时才会进入图，避免仅凭转换声明产生误报。
- 条件分支的保守模式不会把"分支当前不可达"当作安全前提。
- MLS sensitivity/category 元数据不属于 TE/AVTAB 核验所需字段；本核心加载器要求扩展 MLS 表为空，避免将未核验数据误认为已通过门禁。

## 测试覆盖

测试构造 policy.33 二进制载荷，并覆盖：

- policy.30–policy.33 合法头与完整符号表解析；
- Attribute 展开触发的 neverallow 违规；
- 条件布尔真/假分支隐藏放行与 worst-case 分析；
- 256-bit xperm 规则、高危控制权限放行；
- 多跳 `untrusted_app -> helper_t -> init_t` 提权路径；
- 起点域可写 `init_exec_t` 导致的 entrypoint 注入；
- 非法魔数、非法标识、版本越界、未知配置位、异常表计数、逐段截断和尾随数据。
