# nft_audit

纯 C++17、零外部依赖的 `nftables` 策略静态冲突与安全绕过审计库。它面向策略控制面，
在把多团队下发的表、base chain、子链和规则表达式合并推送到宿主机之前，检查执行拓扑、
规则阴影、分片逃逸、连接跟踪缺陷和默认策略风险。

库只依赖 C++17 标准库，可编译为静态库 `nft_audit`，并提供原生测试与命令行审计工具。

## 构建与测试

要求支持 C++17 的编译器（已使用 Apple Clang 21 验证）。题目要求的严格参数已写入 CMake：

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接按题目参数编译测试：

```bash
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -Iinclude \
  src/intervals.cpp src/model.cpp src/audit.cpp src/parser.cpp \
  tests/test_nft_audit.cpp -o nft_audit_tests
./nft_audit_tests
```

命令行读取支持的 nftables 风格审计 DSL：

```bash
./build/nft_audit_cli examples/least_privilege.nft-audit
./build/nft_audit_cli examples/vulnerable_policy.nft-audit
```

合法示例返回 `0`；存在 error 或 warning 时 CLI 返回 `1`，文件无法读取返回 `2`。

## 嵌入 API

```cpp
#include "nft_audit/audit.hpp"
#include "nft_audit/model.hpp"

using namespace nft_audit;

PolicyModel model;
Table table;
table.name = "team-a";

Chain input;
input.table = table.name;
input.name = "input";
input.kind = ChainKind::Base;
input.hook = HookType::Input;
input.has_priority = true;
input.priority = 0; // 数值越小越先执行
input.policy = ChainPolicy::Drop;

Interval metadata{};
parseIpv4Interval("169.254.169.254", metadata);
input.rules.push_back(makeFragmentGuardDropRule());
input.rules.push_back(makeCtInvalidDropRule());
input.rules.push_back(makeIpv4DropRule(FieldId::IPv4Destination, {metadata}));
input.rules.push_back(makePortDropRule(FieldId::TCPDestinationPort, {22, 2379}));

table.chains.push_back(std::move(input));
model.tables.push_back(std::move(table));

AuditReport report = auditPolicy(model);
for (const Issue& issue : report.issues) {
    std::cerr << formatIssue(issue) << '\n';
}

if (!report.clean()) {
    // 阻断发布或把问题回传给策略编排平台
}
```

文本模型也可以通过 `parseNftAuditText()` 载入；解析诊断放在 `ParseResult::diagnostics`，
随后仍应调用 `auditPolicy(parsed.model)` 执行语义审计。

## 审计能力

- **多表与 Hook 拓扑**：解析 `table`、`chain`、`prerouting/input/forward/output`、
  整数 `priority`、`policy accept/drop`，以及同表常规子链的 `jump`/`goto`。
- **执行顺序**：同一 Hook 按 `(priority, 模型声明顺序)` 排序；子链在跳转位置展开，
  形成带调用路径的规则出现序列。
- **拓扑拦截**：报告缺失跳转目标、跨表/跳向 base chain、`jump/goto` 环，以及超过
  16 层 chain frame 的嵌套路径。
- **表达式语义**：建模 `payload` 字段提取、`meta`、`ct state`、`bitwise` 掩码、
  `cmp` 比较、`lookup` 区间/前缀集合和终结 verdict。
- **规则阴影**：把规则条件归一化为区间集、位测试和 CT 状态集，使用区间交/包含与
  位约束蕴含证明判断较早 `accept` 是否完全覆盖较晚 `drop`，并报告精确规则对。
- **分片绕过**：当链过滤 TCP/UDP 端口或 TCP flags，且其前没有
  `ip frag-off & 0x1fff != 0 drop` 一类非首片守卫，同时模型未声明分片重组启用时，
  报告 `FRAGMENT_BYPASS_RISK`。
- **连接跟踪**：包含 `ct state` 规则但可达图中没有 `ct state invalid drop` 时，
  报告 `CT_INVALID_DROP_MISSING`，覆盖 `SYN+FIN` 等畸形组合包绕过状态防火墙的风险。
- **默认策略**：`policy accept` 的 base chain 若尾部没有无条件 `drop`，或没有通过
  无匹配条件的 `jump/goto` 进入最终无条件拒绝链，报告
  `DEFAULT_ACCEPT_WITHOUT_FALLBACK`。

## 支持的 DSL 子集

解析器面向控制面交换的结构化策略文本，支持常见审计表达式，而不是完整 `nft` 语法：

```nft
table inet filter {
  chain input {
    type filter hook input priority 0; policy drop;
    ct state invalid drop
    ip frag-off & 0x1fff != 0 drop
    ct state { established, related } accept
    ip saddr 10.0.0.0/24 tcp dport 22 accept
    ip daddr 169.254.169.254 drop
    tcp dport { 22, 2379 } drop
    tcp flags & 0x17 == 0x02 drop
    jump mgmt
  }

  chain mgmt {
    ...
  }
}
```

顶层可声明 `option fragment-reassembly enabled;` 或
`options { conntrack enabled; fragment-reassembly enabled; }`，用于表达控制面已知的
连接跟踪分片重组能力。

## 发现代码

| Code | 含义 |
| --- | --- |
| `JUMP_CYCLE` | `jump`/`goto` 形成循环 |
| `CHAIN_DEPTH_EXCEEDED` | 链嵌套超过 16 层 |
| `MISSING_JUMP_TARGET` | 跳转目标不存在 |
| `INVALID_JUMP_TARGET` | 跨表或跳向 base chain |
| `RULE_SHADOWED` | 较早宽泛 accept 完全覆盖较晚敏感 drop |
| `FRAGMENT_BYPASS_RISK` | 缺少分片守卫或重组缓解 |
| `CT_INVALID_DROP_MISSING` | 未丢弃 `ct state invalid` |
| `DEFAULT_ACCEPT_WITHOUT_FALLBACK` | accept 默认链尾部缺少兜底拒绝 |
| `PARSE_ERROR` / `INVALID_MODEL` | 文本或模型结构错误 |

## 测试覆盖

`tests/test_nft_audit.cpp` 使用零依赖断言运行器覆盖：

- 多表、不同 priority 的跨表规则阴影与精确冲突对；
- `jump`/`goto` 混合环和 17 层嵌套深度；
- `ct state invalid` 丢弃缺失告警；
- IPv4 非首片/微小分片绕过端口与 TCP flags 检测，以及重组启用后的抑制；
- 合法最小权限策略经解析器和审计引擎后零发现；
- 区间合并、相交、CIDR 与包含关系。

## 设计边界

- 区间证明针对 IPv4 地址、L4 端口、协议号、`frag-off` 和 TCP flags 等数值域；
  IPv6/接口名等不参与数值区间包含证明，按不透明选择器保守处理。
- 同 Hook 的 base chain 按 priority 升序构造审计执行序；相同 priority 使用模型声明顺序。
- 阴影检测只在能证明语义包含时报告，避免基于字符串或近似匹配产生误报。
- 本库是发布前静态审计与策略冲突解释器，不替代内核规则加载、`nft --check` 或运行时验证。
