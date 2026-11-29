# audit_guard — 内核审计规则静态核验库

面向 `NETLINK_AUDIT` 下发前的 `struct audit_rule_data` 二进制规则列表，
提供线格式边界核验、语义合规核验与强制审计基线旁路分析。纯 C++17 静态库，
零第三方依赖，使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

## 目录结构

- `include/audit_guard/audit_guard.h`：公共 API、内核常量、`Rule`/`Baseline`/`Violation` 模型
- `src/wire_parser.cpp`：小端线格式解析、1040 字节固定头与变长 `buf` 边界、字符串切片消费
- `src/semantic_checks.cpp`：运算符、过滤表兼容性、字段重复/冲突、`AUDIT_ARCH` 强制
- `src/policy_analyzer.cpp`：EXCLUDE 事件屏蔽、首匹配 NEVER 遮蔽、基线覆盖盲区、root 豁免
- `src/validator.cpp`：三阶段核验总入口 `validate_rule_blob`
- `tests/`：自包含单元测试（30 个用例）与线格式构造器

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

产物为静态库 `libaudit_guard.a` 与测试可执行文件 `audit_guard_tests`。

## 核验模型

### 1. 线格式与字符串切片

- 固定头按小端解析：`flags`、`action`、`field_count`、`mask[64]`、
  `fields[64]`、`values[64]`、`fieldflags[64]`、`buflen`，记录总长必须精确
  等于 `1040 + buflen`（`size_t` 运算，杜绝 32/64 位回绕）。
- `field_count <= 64`，未使用槽位 `[field_count..63]` 必须全零。
- `flags` 限定 `USER(0)/TASK(1)/EXIT(4)/EXCLUDE(5)/FS(6)`，
  `action` 限定 `AUDIT_NEVER(0)/AUDIT_ALWAYS(2)`。
- 字符串字段（`AUDIT_WATCH/DIR/EXE/FILTERKEY/SUBJ_*/OBJ_*`）按 `fields[i]`
  顺序从 `buf` 消费 `values[i]` 字节：拦截累加越界（`STRING_OVERRUN`）、
  未消费隐藏尾部（`HIDDEN_TRAILING_BYTES`）、内嵌 `NUL`（`EMBEDDED_NUL`）；
  路径字段强制绝对路径并拦截 `..` 穿越分量。

### 2. 运算符、位图与架构混淆

- `fieldflags[i]` 限定 8 种合法比较掩码；字符串字段仅允许 `EQUAL/NOT_EQUAL`。
- `mask[64]` 共 2048 个系统调用位，按 `mask[nr/32] & (1U << nr%32)` 解码。
- `EXIT` 表中命中具体系统调用的规则强制包含 `AUDIT_ARCH`，缺失即报
  `MISSING_ARCH_FILTER_BYPASS`，阻断 32 位兼容 ABI 系统调用号混淆。
- `EXCLUDE` 表仅接受 `AUDIT_MSGTYPE` 且不得携带系统调用位图；
  `AUDIT_WATCH/DIR/EXE` 仅限 `EXIT` 表；互斥字段重复报 `FIELD_CONFLICT`。

### 3. 规则链首匹配与基线旁路

- `AUDIT_FILTER_EXCLUDE` 优先于 `EXIT`：屏蔽强制保留事件类型报
  `MANDATORY_EVENT_EXCLUDED`（支持 `EQUAL` 与 `BIT_MASK/BIT_TEST`）。
- 同一 `EXIT` 表按顺序首条匹配生效：对基线每个 `(arch, syscall)` 目标模拟
  `uid==0` 事件，前置 `AUDIT_NEVER` 短路报 `NEVER_RULE_SHADOWS_ALWAYS`；
  无任何有效 `AUDIT_ALWAYS` 覆盖报 `BASELINE_SYSCALL_UNCOVERED`。
- `forbid_root_exemption` 开启时，豁免 `uid==0` 的 NEVER 规则报
  `ROOT_EXEMPTION_FORBIDDEN`；强制特权路径由 `mandatory_paths` 校验覆盖。

## 嵌入方式

```cpp
#include "audit_guard/audit_guard.h"

audit_guard::Baseline baseline;
baseline.mandatory_syscalls = {
    {audit_guard::AUDIT_ARCH_X86_64, 59},  // execve
};
baseline.mandatory_event_types = {audit_guard::AUDIT_EXECVE};
baseline.forbid_root_exemption = true;

auto result = audit_guard::validate_rule_blob(blob.data(), blob.size(),
                                              baseline);
if (!result.ok()) {
  for (const auto& v : result.violations) {
    // audit_guard::to_string(v.code)、v.rule_index、v.detail
  }
}
```
