# usns_audit — 嵌套 User Namespace 静态安全审计库

面向多租户容器编排控制面的可嵌入 C++17 静态库，在准入嵌套 Linux User
Namespace 配置快照前，对 `uid_map`/`gid_map`、`setgroups` 策略及父子继承树
执行静态安全核验。零第三方依赖，仅使用 C++17 标准库。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标 `usns_audit` 与测试目标均以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，零告警通过
（Apple clang 21）。产物为静态库 `libusns_audit.a`，对外仅暴露
`include/usns_audit/` 下的头文件接口。

## 模块与接口

统一头文件：`include/usns_audit/usns_audit.hpp`

- `map_validator.hpp`
  - `parse_map_text`：解析 `inside outside length` 三列文本，非法行报
    `SyntaxError` 并跳过。
  - `validate_map_table`：单表全量校验——空表 `EmptyMap`、超过
    `MAX_MAP_ENTRIES=340` 条 `TooManyEntries`、`length==0`（`ZeroLength`）、
    `inside_id+length`/`outside_id+length` 的 32 位回绕
    （`InsideWrapAround`/`OutsideWrapAround`，全程使用 `uint64_t` 运算）、
    覆盖保留值 `0xFFFFFFFF`（`INVALID_UID`/`INVALID_GID`，
    `InvalidIdCovered`），以及对 inside/outside 两组半开区间分别做扫描线
    重叠检测（`InsideOverlap`/`OutsideOverlap`），保证单射与逆映射唯一。
  - `merge_intervals` / `is_fully_covered` / `intervals_intersect`：
    归一化区间并集、并集覆盖判定与相交判定。
- `namespace_tree.hpp`
  - `validate_namespace_tree`：构建以 `init_user_ns` 为根的有向树，拦截
    重复 ID（`DuplicateNamespaceId`）、无根/多根（`NoRoot`/`MultipleRoots`）、
    悬空父引用（`DanglingParent`）、父链环路（`ParentCycle`，三色 DFS）、
    嵌套深度超过 `MAX_NS_DEPTH=32`（`DepthExceeded`）；对每个非根节点，
    核验每条映射的 outside 区间必须被直接父命名空间 inside 区间并集 100%
    覆盖（`ParentCoverageViolation`）；对 `has_cap_setgid==false` 的非特权
    命名空间，写入 `gid_map` 时强制 `setgroups=deny`（`SetgroupsRequired`，
    对应 CVE-2014-8989 类提权）且仅允许把创建者自身有效 GID 以长度 1
    映射到自身（`UnprivilegedGidRestriction`）。
- `id_resolver.hpp`
  - `IdResolver::resolve_to_host`：多级区间投影，把任意深层命名空间的
    inside 区间沿父链逐段切分、平移并合并，归约到 `init_user_ns` 的宿主机
    真实 UID/GID 区间集合（结果为排序、互不相交的归一化半开区间）。
- `policy_audit.hpp`
  - `audit_policy`：依据 `SecurityPolicy` 拦截可递推至受保护宿主 ID 的
    泄漏（`ProtectedHostIdLeak`，如 `0` 与 `[0,1000)`）、超出租户授权
    subuid/subgid 池（`TenantPoolViolation`），以及不同租户子树解析到
    宿主机后的非空交集（`CrossTenantOverlap`，跨租户文件属主碰撞）。
  - `audit_snapshot`：一站式门面，按“单表校验 → 树结构/覆盖/setgroups
    校验 → 全链路宿主机解析与策略审计”的顺序执行，收集全部问题后返回。

## 审计问题模型

所有接口返回 `AuditResult`，其 `issues` 为 `AuditIssue` 列表，每项携带
`AuditCode`、命名空间 ID、`IdKind`、区间起止、租户名与人类可读细节；
`AuditResult::ok()` 与 `has_code()` 便于调用方做准入判定。

## 单元测试覆盖

`tests/test_audit.cpp`（自带极简断言框架，无第三方依赖）覆盖：

1. 合法三层嵌套双租户快照全量隔离通过，并校验宿主机递推解析结果；
2. `inside_id+length` 32 位回绕及覆盖 `0xFFFFFFFF`（含 outside 侧）；
3. outside 区间自重叠破坏双射、inside 自重叠、相邻半开区间合法；
4. 子命名空间引用父空间未映射 ID 的覆盖违规；
5. 非特权 `gid_map` 未设 `setgroups=deny` 及越权 GID 映射；
6. 三层嵌套深处隐蔽映射回宿主机 `uid 0` 的特权泄漏与租户池逃逸；
7. 双租户宿主机 subuid 区间重叠的跨租户碰撞；
8. 340 条上限、空表、零长度、悬空父引用、32 层深度上限、父链环路与
   文本解析语法错误等边界场景。
