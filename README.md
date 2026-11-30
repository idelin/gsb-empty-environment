容器运行时节点安全治理平台与 Linux Cgroup v2 eBPF 策略审核模块在挂载、更新或重排多租户容器层级树上的 cgroup BPF 钩子前，需要对整个 Cgroup v2 树及各节点挂载的 `BPF_CGROUP_INET_INGRESS`、`BPF_CGROUP_INET_EGRESS` 与 `BPF_CGROUP_DEVICE` 程序链执行静态防逃逸核验，阻断租户子容器利用祖先误配 `BPF_F_ALLOW_OVERRIDE` 静默覆盖宿主机强制安全过滤程序、防止因 `BPF_F_ALLOW_NONE`/`MULTI`/`OVERRIDE` 标志位冲突或超限 `BPF_CGROUP_MAX_PROGS (64)` 破坏策略挂载，以及杜绝 `BPF_CGROUP_DEVICE` 链缺失默认拒绝策略或网络链遗漏高危 CIDR 阻断导致容器逃逸。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **Cgroup v2 层级树拓扑与内核 `attach_flags` 兼容性核验**：接收 Cgroup v2 节点树（含 `cgroup_id`、`parent_id`、节点路径、租户隔离角色标记以及每个挂载点 `BPF_CGROUP_INET_INGRESS` / `BPF_CGROUP_INET_EGRESS` / `BPF_CGROUP_DEVICE` 上挂载的程序列表与 `attach_flags`）；校验拓扑严格为单根无环有向树（拦截环路、孤儿节点、重复 `cgroup_id` 及超限深度）；严格按 Linux 内核 `kernel/bpf/cgroup.c` 语义校验每个挂载点：(a) 严厉拦截同时置位 `BPF_F_ALLOW_OVERRIDE (0x01)` 与 `BPF_F_ALLOW_MULTI (0x02)` 或含未知标志位（`INVALID_FLAG_COMBINATION`）；(b) `BPF_F_ALLOW_NONE (0)` 模式下同节点至多挂载 1 个程序，且严厉拦截任何子孙节点在祖先已使用 `BPF_F_ALLOW_NONE` 的同挂载点上附加程序（内核拒载冲突 `ANCESTOR_NONE_CONFLICT`）；(c) 校验 `BPF_F_ALLOW_MULTI` 祖先与子孙标志兼容性，严厉拦截祖先采用 `MULTI` 时子孙降级使用 `OVERRIDE` 或 `NONE` 导致的不合法继承配置，以及同一节点重复挂载相同 `prog_id`。
2. **内核 `effective` 生效程序链精确求值与祖先强制策略防覆写（Override Escape）审计**：严格按 Linux 内核 `compute_effective_progs` 语义自顶向下逐节点计算每个挂载点的最终生效执行序列 `effective[node][attach_type]`：当祖先使用 `BPF_F_ALLOW_OVERRIDE` 且子孙自身挂载了同类型程序时，子孙程序将替换遮蔽该祖先程序；当使用 `BPF_F_ALLOW_MULTI` 时，按规范继承顺序累计祖先与当前节点全部程序，且强制每个节点的最终 `effective` 长度严格不超过内核硬上限 `64`（拦截 `EFFECTIVE_PROG_LIMIT_EXCEEDED`）；结合调用方提供的宿主机强制安全基线（必须在全部非特权租户/容器叶子节点生效的强制安全 `prog_id` 集合），精准检出任一租户叶子节点因祖先误配 `BPF_F_ALLOW_OVERRIDE` 导致宿主机强制 BPF 程序从最终 `effective` 链中被静默驱逐的策略逃逸（`MANDATORY_PROG_OVERRIDDEN`）。
3. **`BPF_CGROUP_DEVICE` 与 `INET_INGRESS`/`EGRESS` 联合 AND 语义安全闭包核验**：结合每段 BPF 程序声明的静态规则摘要（`BPF_CGROUP_DEVICE` 含设备类型 `char`/`block`、主/次设备号通配、`r`/`w`/`m` 访问掩码放行/拒绝表及默认返回值；`INET_INGRESS`/`EGRESS` 含 IPv4 CIDR 前缀与端口放行/阻断表及默认返回值），按 Linux 内核 cgroup BPF 多程序联合语义（`effective` 链中所有程序均返回 `1` 才放行，任一程序返回 `0` 即阻断）对全部非特权容器叶子节点执行静态闭包求值：(a) 严厉拦截 `BPF_CGROUP_DEVICE` 最终 `effective` 链为空（默认全放行）或允许访问调用方声明的高危宿主机设备（如 `block major=8` 磁盘、`char major=1 minor=1` `/dev/mem` 或任意 `mknod` 越权，`DEVICE_CGROUP_ESCAPE`）；(b) 严厉拦截 `INET_INGRESS`/`EGRESS` 最终 `effective` 链未能阻断调用方声明的禁止访问敏感目标（如云元数据地址 `169.254.169.254/32` 任意端口，`NET_POLICY_BYPASS`）。

交付头文件、源码、构建配置与单元测试，覆盖合法多层 Cgroup v2 树（根/租户层采用 `BPF_F_ALLOW_MULTI` 叠加强制设备白名单与元数据阻断、子容器合法追加附加过滤且总长度 `<= 64`）全量通过、祖先误配 `BPF_F_ALLOW_OVERRIDE` 被子容器程序覆盖驱逐宿主机强制程序、祖先 `BPF_F_ALLOW_NONE` 与子孙挂载冲突、`OVERRIDE | MULTI` 非法标志组合、跨多层累计生效程序超过 64 上限、容器叶子节点 `BPF_CGROUP_DEVICE` 链为空或放行 `/dev/mem` 逃逸，以及子容器网络链遗漏阻断 `169.254.169.254/32` 等系统安全场景。

---

## 实现说明

本仓库提供一个零第三方依赖的 C++17 静态库 `cgbpf_audit`，只使用 C++
标准库，可直接嵌入容器运行时/节点治理平台的发布前或准入控制流水线。

### 目录结构

- `include/cgbpf/audit.hpp`：唯一公共头文件，声明数据模型、错误码与
  `cgbpf::Auditor` 接口。
- `src/audit.cpp`：全部核验逻辑，构建为 `libcgbpf_audit.a`。
- `tests/`：零依赖的内置断言框架与 28 个单元测试。
- `tools/ar`、`tools/ranlib`：精简 CI 镜像上绕过失效 `xcrun` 垫片的
  cctools 归档包装脚本，常规环境自动回退系统 `ar`/`ranlib`。

### 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库与测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译
（另在 CI 中验证过 `-Wpedantic`），零告警。

### 核验流水线（对齐 `kernel/bpf/cgroup.c`）

1. **拓扑核验**：重复 `cgroup_id`、孤儿节点、多根、三色 DFS 环路检测、
   BFS 深度上限（`AuditConfig::max_depth`，默认 64）。
2. **挂载标志核验**：未知标志位与 `OVERRIDE|MULTI` 同时置位
   （`INVALID_FLAG_COMBINATION`）；`BPF_F_ALLOW_NONE` 同节点多程序
   （`NONE_MODE_MULTIPLE_PROGS`）；同节点重复 `prog_id`
   （`DUPLICATE_PROG_ID`）；自根向下的祖先/子孙标志兼容性
   （`ANCESTOR_NONE_CONFLICT`、`INCOMPATIBLE_DESCENDANT_FLAG`）。
3. **生效链求值**：按 `compute_effective_progs()` 语义，`MULTI` 累加、
   `OVERRIDE`/`NONE` 替换遮蔽，顺序为根程序在前、最深层在后；长度超过
   `BPF_CGROUP_MAX_PROGS (64)` 报 `EFFECTIVE_PROG_LIMIT_EXCEEDED`。
4. **防逃逸闭包**（仅针对非特权叶子节点）：
   - 强制基线 `prog_id` 必须仍存在于任一 `effective` 链，否则报
     `MANDATORY_PROG_OVERRIDDEN`；
   - `BPF_CGROUP_DEVICE` 链为空即内核默认全放行，或 AND 链允许调用方
     声明的高危设备（如 `block major=8`、`char 1:1 /dev/mem`、任意
     `mknod`），报 `DEVICE_CGROUP_ESCAPE`；
   - `INET_INGRESS`/`EGRESS` 链按 AND 语义（全部程序返回 1 才放行）
     未能阻断敏感 CIDR（默认含 `169.254.169.254/32`）时报
     `NET_POLICY_BYPASS`。

### 最小用法

```cpp
#include "cgbpf/audit.hpp"

cgbpf::Auditor auditor;
cgbpf::AuditResult result = auditor.audit(nodes, config);
if (!result.ok()) {
  for (const auto& finding : result.findings) {
    // cgbpf::Auditor::code_name(finding.code)
  }
}
// result.effective[node_index][attach_type] 为精确求值的生效程序序列。
```

### 错误码

`EMPTY_TREE`、`DUPLICATE_CGROUP_ID`、`ORPHAN_NODE`、`MULTIPLE_ROOTS`、
`CYCLE_DETECTED`、`TREE_DEPTH_EXCEEDED`、`INVALID_FLAG_COMBINATION`、
`NONE_MODE_MULTIPLE_PROGS`、`DUPLICATE_PROG_ID`、`ANCESTOR_NONE_CONFLICT`、
`INCOMPATIBLE_DESCENDANT_FLAG`、`EFFECTIVE_PROG_LIMIT_EXCEEDED`、
`MANDATORY_PROG_OVERRIDDEN`、`DEVICE_CGROUP_ESCAPE`、`NET_POLICY_BYPASS`、
`INVALID_RULE_FORMAT`、`MISSING_PROGRAM_RULES`。
