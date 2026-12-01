# RFC 5280 Valid Policy Tree Engine

纯 C++17、零第三方依赖的有效策略树求值器，用于金融监管跨机构 PKI
网关中的证书链业务策略校验。实现覆盖 RFC 5280 Section 6.1.3–6.1.5
的策略树扩展、修剪、`PolicyMappings` 更新、计数器衰减和最终
`user-initial-policy-set` 交集。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标为 `rfc5280_policy`，别名 `rfc5280::policy`。开启 C++17 和
`-Wall -Wextra -Wconversion -Werror`。

## 使用

输入路径按“信任锚之后的证书”排列，第一项是路径中的第一张证书，
最后一项是终端实体证书。引擎内部在深度 0 创建 RFC 算法所需的
`anyPolicy` 根节点。

```cpp
#include "rfc5280/valid_policy_tree.hpp"

using namespace rfc5280;

Certificate root;
root.certificate_policies = std::vector<PolicyInformation>{
    {"1.3.6.1.4.1.9000.1.1", {}}};

Certificate intermediate;
intermediate.certificate_policies = std::vector<PolicyInformation>{
    {"1.3.6.1.4.1.9000.1.1", {}}};
intermediate.policy_mappings = std::vector<PolicyMapping>{
    {"1.3.6.1.4.1.9000.1.1", "1.3.6.1.4.1.9000.1.2"}};

Certificate leaf;
leaf.certificate_policies = std::vector<PolicyInformation>{
    {"1.3.6.1.4.1.9000.1.2", {}}};

PolicyValidationOptions options;
options.user_initial_policy_set = {"1.3.6.1.4.1.9000.1.2"};
options.initial_explicit_policy = true;

ValidPolicyTreeEvaluator evaluator;
PolicyValidationResult result =
    evaluator.evaluate({root, intermediate, leaf}, options);

if (!result.valid || !result.has_acceptable_policy) {
    // 拒绝路径；result.error / result.error_message 给出原因。
}
```

空 `user_initial_policy_set` 按 RFC 的 `any-policy` 处理；显式包含
`2.5.29.32.0` 也按 `any-policy` 处理。

## 安全语义

- `PolicyMappings` 的 `issuerDomainPolicy` 或 `subjectDomainPolicy`
  出现 `anyPolicy` 时无条件失败，不依赖任何计数器。
- `inhibit_any_policy == 0` 后，证书中的 `anyPolicy` 不再能匹配具体
  策略；策略树中已有的 `anyPolicy` 节点也不能作为后续具体策略的
  匹配父节点。
- `policy_mapping == 0` 时，携带 `PolicyMappings` 的证书立即失败。
- `explicit_policy == 0` 且最终有效策略集为空时强制失败。
- 最终策略集是叶层有效策略与 `user-initial-policy-set` 的交集。
  `authority_constrained_policies` 保存交集前的叶层策略。
- 策略树默认最多 100000 个节点，防止恶意交叉签名造成指数膨胀；
  可通过 `max_tree_nodes` 调整，`0` 表示不限制。

## 业务等级硬化

RFC 5280 本身不会从 OID 推断业务保障等级。网关在需要禁止
OV/Bronze 策略经 `PolicyMappings` 提升为 EV/Gold 策略时，应提供
调用方认可的等级表并开启单调性检查：

```cpp
options.policy_assurance_levels = {
    {"1.3.6.1.4.1.9000.1.1", 1},  // Bronze/OV
    {"1.3.6.1.4.1.9000.1.3", 3},  // EV
};
options.enforce_non_escalating_policy_mappings = true;
```

启用后，若映射两端缺少等级，或
`subjectDomainPolicy` 的等级高于 `issuerDomainPolicy`，路径失败。
该检查是业务层附加约束，不改变 RFC 默认行为。

若要求目标策略必须在链首即进入策略树，可开启
`seed_tree_with_user_policy_set`。这会阻止“链首低策略合法、末端高通配
策略恰好落在用户集合”的交叉域路径；代价是跨域映射链必须在
`user-initial-policy-set` 中同时声明源策略。

`require_acceptable_policy` 可把“RFC 路径有效但无用户可接受策略”
也视为失败，适合强策略网关。

## 测试覆盖

- 三级联邦 `PolicyMappings` 正常通过。
- `PolicyMappings` 中任一方向出现 `anyPolicy` 被硬拒绝。
- `InhibitAnyPolicy` 衰减到零后阻断通配匹配。
- `InhibitPolicyMapping` 到零后拒绝后续映射。
- `requireExplicitPolicy` 下空策略树被拒绝。
- 最终用户策略交集、`anyPolicy` 展开、业务等级防升级和策略树节点
  上限等附加路径。
