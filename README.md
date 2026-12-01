# sepolicy_gate — 可嵌入的 SELinux TE 策略门禁核验库

面向高安全服务器操作系统发布流水线的纯 C++17 核验库：在把编译后的 SELinux
策略矩阵加载进内核 LSM 之前，直接解析结构化 Type Enforcement（TE）规则、
Attribute 展开表、Role/User 绑定与 `neverallow` 断言，展开全部 Attribute 宏
与取反/差集集合，核对安全底线，构建有向信息流与域提权图，搜索多跳逃逸路径，
并审计 `permissive` 白名单与 MLS/MCS 类别边界。

- 纯 C++17，**零第三方依赖**；
- 以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，**零告警**；
- 提供静态库 `sepolicy_gate`、CLI `sepolicy-gate`、API 示例与 15 个测试套件、
  161 项断言的单元测试 / 11 项 CTest 端到端测试。

## 能力与需求对照

| 任务要求 | 实现位置 | 覆盖测试 |
| --- | --- | --- |
| 解析类型/Attribute 归属/`allow`/`dontaudit`/`auditallow`/`type_transition`/`neverallow` | `src/parser.cpp`、`include/sepolicy_gate/policy.h` | `test_parser_and_attribute_expansion` |
| 完整展开 Attribute 宏、并集、差集 `A - B`、取反 `~A`/`!A`、全集 `*`、`self` | `src/model.cpp`（`evaluateSet`） | 同上 + neverallow 差集用例 |
| 全部 `neverallow` 直接/经 Attribute 间接违反检测 | `src/analyzer.cpp`（`auditNeverallow`） | 合规放行、Attribute 间接违反、差集违反 |
| 有向信息流 + 域提权图；`write/relabelto` + `transition` + `entrypoint` 组合 | `buildGraph` / `deriveEscalationSteps` | 两跳写脚本+`type_transition` |
| 进程注入 `ptrace`/`setcurrent`/`dyntransition` | 图边 `process-inject` | `test_ptrace_injection_path_detected` |
| 策略自修改 `security:load_policy`/`setenforce` | 图边 `policy-modify` → 虚拟汇点 | `test_policy_self_modification_path_detected` |
| 起点 `httpd_t`/`container_t`，终点 `init_t`/`kernel_t`/`unconfined_t` 多跳搜索 | `findEscapePaths`（DFS + 深度/路径上限） | 两跳链、自定义起止点 |
| `permissive` 受限网络服务域拦截 + 白名单审计 | `auditPermissive` | 误设 `permissive httpd_t`、白名单放行/拒绝 |
| MCS/MLS 类别边界：`mcs_constrained_type` 与 `c1,c2` 跨租户互访 | `auditMcs` | 跨租户拦截、合规放行、单类型多类别 |
| 五项规定单元测试场景 | `tests/test_*.cpp` + `examples/policies/*.te` | `ctest` 全绿 |

## 目录结构

```
include/sepolicy_gate/   公共 API：diagnostic.h policy.h parser.h model.h
                         analyzer.h gate.h（嵌入服务只需要这些头文件）
src/                     实现：tokenizer / parser / model / analyzer / gate
tools/sepolicy_gate_cli.cpp  命令行门禁工具
examples/api_quickstart.cpp   库嵌入示例
examples/policies/       五个规定场景的结构化策略样例（CLI/CTest 使用）
tests/                   零依赖测试框架与全部单元测试
scripts/verify.sh        一键配置 + 严格构建 + ctest
CMakeLists.txt           库 / CLI / 示例 / 测试与 CTest
```

## 构建与测试

要求 C++17 编译器（已在 Apple clang 21 / Linux clang、g++ 环境验证）与
CMake ≥ 3.16。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或一键：scripts/verify.sh
```

库与所有目标均使用任务规定的严格标志；可单独验证：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Isrc \
        -fsyntax-only src/policy.cpp src/tokenizer.cpp src/parser.cpp \
        src/model.cpp src/analyzer.cpp src/gate.cpp
```

> macOS 镜像说明：若 `PATH` 中优先的 `ar`/`ranlib` 是 `/usr/bin` 下依赖
> xcode-select 的桩程序（报 “No developer tools were found”），
> `CMakeLists.txt` 会自动改用 `/Library/Developer/CommandLineTools/usr/bin`
> 下的真实 `ar`/`ranlib`。也可在配置时显式传
> `-DCMAKE_AR=$(xcrun --find ar 2>/dev/null || echo /usr/bin/ar)`。

## CLI 使用

```bash
# 人类可读报告；退出码 0=门禁通过，1=发现违规，2=用法/IO 错误
./build/sepolicy-gate examples/policies/two_hop_escape.te

# 机器可读 JSON（门禁服务可直接消费）
./build/sepolicy-gate --json examples/policies/permissive_httpd.te

# 信息流/提权图 DOT 输出（可交给 Graphviz）
./build/sepolicy-gate --dot examples/policies/injection_ptrace.te

# 多文件策略集合合并核验
./build/sepolicy-gate --json policy/core.te policy/containers.te

# 自定义审计参数
./build/sepolicy-gate --whitelist migration_audit_t,canary_t \
                      --start httpd_t,container_t \
                      --target init_t,kernel_t,unconfined_t \
                      --restricted httpd_t,container_t \
                      --max-depth 8 policy.te
```

样例策略与预期结果（均已注册为 CTest）：

| 策略文件 | 预期退出码 | 关键 finding code |
| --- | --- | --- |
| `examples/policies/compliant_minimal.te` | 0 | —（合规最小权限放行） |
| `examples/policies/neverallow_attribute_violation.te` | 1 | `NEVERALLOW_VIOLATION`（+ `PRIV_ESCAPE_PATH`） |
| `examples/policies/two_hop_escape.te` | 1 | `PRIV_ESCAPE_PATH`：`httpd_t -> httpd_cgi_t -> init_t` |
| `examples/policies/permissive_httpd.te` | 1 | `PERMISSIVE_RESTRICTED_DOMAIN` |
| `examples/policies/mcs_cross_tenant.te` | 1 | `MCS_TYPE_NOT_CONSTRAINED` + `MCS_CROSS_TENANT_FLOW` |
| `examples/policies/mcs_compliant.te` | 0 | 仅信息级 `MCS_CROSS_TENANT_ALLOW` |
| `examples/policies/injection_ptrace.te` | 1 | `PRIV_ESCAPE_PATH`（`process-injection`） |
| `examples/policies/policy_self_modification.te` | 1 | `PRIV_ESCAPE_PATH`（`policy-control`） |

JSON 报告结构：`passed`、`summary`（各类计数）、`findings[]`
（`code/severity/message/location/detail/evidence`）、`escape_paths[]`
（`hops/nodes/target/steps[]`）、`graph`（`nodes/edges[]`）。

## 策略 DSL 语法

解析器面向“结构化 TE 矩阵”，语法接近 SELinux TE 且对前向引用、注释与
多文件合并友好。注释支持 `#`、`//` 与 `/* ... */`；语句以 `;` 结束。

```te
# 类型与 Attribute
type httpd_t;
attribute domain;
attribute mcs_constrained_type;
typeattribute httpd_t domain;          # 标准归属形式（支持逗号/多参数/花括号）
attribute web_domain { httpd_t www_t }; # Attribute 展开表形式（成员自动登记）

# Role/User 绑定
role role_r;
roletype role_r httpd_t httpd_worker_t;   # 或: role role_r types { httpd_t };
user user_u;
userrole user_u role_r;                   # 或: user user_u roles { role_r };

# permissive 白名单审计对象
permissive httpd_t;
permissive { canary_t migration_t };

# MCS 类别与租户标签（类别可写 c1,c2 或 { c1 c2 }，接受 s0: 级别前缀）
mcs_category c1;
mcs_label container_tenant_a_t c1;
mcs_label container_t { c1 c2 };

# TE 规则；类型集合支持原子名、Attribute、{ a b } 并集、A - B 差集、~A 取反、* 全集
allow httpd_t httpd_exec_t:file { read open execute getattr };
dontaudit httpd_t init_t:process signal;
auditallow httpd_t www_t:file read;
neverallow { domain -unconfined_t } unconfined_t:process { ptrace dyntransition };
type_transition httpd_t cgi_script_t:process httpd_cgi_t [object_name];
```

未在核心矩阵中的常见声明（`class`、`sensitivity`、`categoryorder`、
`mlsconstrain`、`type_change`、`bool`、`module` 等）会被安全跳过；未知语句、
未闭合集合、引用未声明类型/角色等均产生带文件与行号的 `PARSE_ERROR` /
`POLICY_UNRESOLVED_NAME` 诊断，而不是崩溃。

## 库 API（嵌入门禁服务）

```cpp
#include "sepolicy_gate/gate.h"

sepgate::GateOptions options;                 // 默认起点/终点/受限域/深度
options.permissiveWhitelist = {"canary_t"};   // 可选白名单

sepgate::GateReport report =
    sepgate::runGateFile("/etc/selinux/matrix.te", options);
// 或 runGateText(text, "matrix.te", options) / runGateFiles({a,b}, options)

if (!report.passed) {                         // 存在 Error 级 finding
    for (const sepgate::Finding& f : report.findings) {
        // f.code / f.severity / f.message / f.location.file:line
    }
    for (const sepgate::EscapePath& p : report.analysis.escapePaths) {
        // p.nodes 例如 ["httpd_t","httpd_cgi_t","init_t"]
    }
}

std::string json = sepgate::renderJson(report);   // 上报门禁服务
std::string dot  = sepgate::renderDot(report);    // 图可视化
```

完整可编译示例见 `examples/api_quickstart.cpp`（CTest `api_quickstart_*`）。

## 核验引擎语义

**展开。** 解析产物保留类型集合表达式树；`resolvePolicy` 建立
`attribute -> 具体类型集合` 与 `type -> attributes` 两张表，把每条规则的
源/目标集合物化为具体类型对（笛卡尔积），`type_transition` 额外展开新域；
差集/取反相对“全部已声明类型”求值。所有后续检查都在展开后的具体规则上进行，
因此 Attribute 宏与集合差集无法隐藏违规。

**neverallow。** 每条 `neverallow S T : C { P... }` 展开为具体约束；对每条
授权规则（`allow` 与 `auditallow` 均授予权限，`dontaudit` 不授权）比较
类名、具体源/目标类型对与权限交集（`*` 为通配）。命中即产生
`NEVERALLOW_VIOLATION`（Error），并附带 neverallow 与授权规则的位置证据和
展开后的类型对。

**提权图与路径。** 从展开后的授权规则构建有向类型图，边类型包括
`file-write`（`write/append/create`）、`file-relabelto`、`file-execute`、
`file-entrypoint`、`file-read`、`process-transition`（`transition`）、
`process-inject`（`ptrace/setcurrent/dyntransition`）、`policy-modify`
（`security:load_policy/setenforce`）。在此之上派生域级逃逸步：

1. `write-transition`：存在 `type_transition D F:process E`，且同时满足
   `allow D E:process transition`、`allow E F:file entrypoint`、
   `allow D F:file execute`，并且 `D` 对入口文件类型 `F` 持有
   `write/append/create` 或 `relabelto`（即可植入/重标记入口）；
2. `process-injection`：存在 `allow D E:process` 且权限含注入原语；
3. `policy-control`：低域持有策略加载/切换权限，直达虚拟汇点
   `__sepgate_policy_control__`（恒为高特权目标）。

随后从配置的低信任起点（默认 `httpd_t`、`container_t`）做带访问集合与深度
上限（默认 8，每起点最多 64 条）的 DFS 简单路径搜索，终点为配置的高特权域
（默认 `init_t`、`kernel_t`、`unconfined_t`）或策略控制汇点；路径按跳数
排序，每条路径产生 `PRIV_ESCAPE_PATH`（Error）与完整证据链。

**permissive 审计。** 展开 `permissive` 集合；若域命中显式受限列表、
受限前缀（`httpd_`、`nginx_`、`apache_`、`container_` 等）或携带
`restricted_net_domain`/`restricted_network_domain` 属性，产生
`PERMISSIVE_RESTRICTED_DOMAIN`。当配置了白名单而 permissive 域不在其中时，
产生 `PERMISSIVE_NOT_WHITELISTED`。

**MCS 审计。** `mcs_label T c...` 记录类型承载的租户类别；携带类别但缺少
`mcs_constrained_type` 属性的类型产生 `MCS_TYPE_NOT_CONSTRAINED`。对授权
规则的具体端点：类别集合不相交即跨租户流；同一多类别类型的自访问按跨租户
实例互访处理。若至少一端未受 MCS 约束，产生 `MCS_CROSS_TENANT_FLOW`
（Error）；两端均带约束时仅记录信息级 `MCS_CROSS_TENANT_ALLOW`（内核 MCS
约束会拦截）。

## Finding 代码

| Code | 级别 | 含义 |
| --- | --- | --- |
| `PARSE_ERROR` / `PARSE_IO_ERROR` | Error | 词法/语法错误或文件不可读 |
| `POLICY_UNRESOLVED_NAME` | Error | 引用未声明的类型/Attribute/Role/User |
| `NEVERALLOW_VIOLATION` | Error | 展开后命中 neverallow 底线 |
| `PRIV_ESCAPE_PATH` | Error | 检出可达高特权域的多跳逃逸路径 |
| `PERMISSIVE_RESTRICTED_DOMAIN` | Error | 受限网络服务域被设为 permissive |
| `PERMISSIVE_NOT_WHITELISTED` | Error | permissive 域不在白名单 |
| `MCS_TYPE_NOT_CONSTRAINED` | Error | 带 MCS 类别但缺 `mcs_constrained_type` |
| `MCS_CROSS_TENANT_FLOW` | Error | 跨 `c1/c2` 类别且无 MCS 强制 |
| `MCS_CROSS_TENANT_ALLOW` | Info | 跨类别规则但两端均受 MCS 约束 |

`GateReport.passed` 仅取决于是否存在 Error 级 finding；CLI 据此返回退出码。

## 测试

- `tests/test_parser.cpp`：全语句解析、行号/文件位置、Attribute 展开表、
  并集/差集/取反、Role/User、permissive、MCS 类别、错误恢复，以及经公共
  文件 API 对 `examples/policies/` 全部样例的集成核验；
- `tests/test_neverallow.cpp`：合规最小权限放行、Attribute 间接违反、
  差集 neverallow；
- `tests/test_escape_graph.cpp`：两跳写脚本+`type_transition` 链
  `httpd_t -> httpd_cgi_t -> init_t`、去掉写权限的阴性对照、ptrace 注入、
  `load_policy/setenforce` 自修改、`relabelto` 植入、`setcurrent/dyntransition`
  动态注入、自定义起止点；
- `tests/test_audit.cpp`：`permissive httpd_t` 拦截、白名单放行/拒绝、
  MCS `c1/c2` 跨租户拦截与合规放行、单容器多类别；
- CTest 另含 8 个 CLI 样例端到端校验与 2 个 API 示例校验。

测试框架为仓库内最小实现（`tests/test_framework.hpp`），不引入任何第三方
测试框架或依赖。
