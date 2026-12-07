# PA-RISC 2.0 空间分段与保护标识裁决库 — 设计说明

本库仅依赖 C++17 标准库（`<array>`、`<cstdint>`、`<vector>`），不抛出异常，
所有裁决结果均通过显式的 `TrapCode` / `AccessResult` 返回，便于高可靠宿主做
确定性验证。

## 1. 模块划分

- `SpaceUnit`：拥有 SR0–SR7，负责空间寄存器选择、全局虚拟地址（GVA）合成，
  以及 MTSP 对 SR5–SR7 的特权拦截。
- `ProtectionUnit`：拥有 PSW.P、PID1–PID4、TLB 数组，负责访问权、保护标识
  匹配与网关提权的全部裁决。

## 2. 空间合成（SR 选择）

- 指令带显式 3 位空间字段时，直接在 SR0–SR7 中选择（可覆盖偏移高位含义）。
- 无显式字段时，取 64 位偏移最高两位（bit 63..62）隐式选择 SR0–SR3：
  `index = (offset >> 62) & 0x3`。
- 选中 SR 的 32 位空间标识与 64 位偏移共同组成 `GlobalVirtualAddress`。
  PA-RISC 2.0 的宽偏移无法与空间标识同时压入单个 64 位字，因此结构体并列
  保存两个字段；`to_canonical()` 另提供 30 位空间 + 34 位偏移的 64 位规范打包。

覆盖测试：`tests/test_space_synthesis.cpp`。

## 3. TLB 条目、AID 与 7 位 AR

- `TlbEntry` 携带 31 位 `aid`（写入时按 `kAidMask` 掩码）与 7 位 `AccessRights`。
- AR 位布局：`type[6:4] | pl1[3:2] | pl2[1:0]`。
  - 类型 4–7 即网关页（`is_gateway()`）。
  - 类型低两位编码常规 r/w/x 权限计数：掩码 `(1 << (type & 3)) - 1`，
    即 0=无、1=只读、2=读写、3=读/写/执行；网关类型 4–7 复用同一编码。
  - `pl1 <= pl2` 为合法性前提，否则 `valid()` 为假并返回
    `InvalidAccessRights`。

## 4. PSW.P 与 PID 写禁止覆盖

当 `PSW.P=1` 时，每次普通访存（读/写/执行）按如下顺序裁决：

1. 特权窗口：普通访存要求 `current_PL <= pl2`（数值越小特权越高）。
2. 网关页不得通过普通访存进入（`GatewayOnNormalAccess`）。
3. AR 类型权限位不足时按读/写/执行分别返回对应 trap。
4. 保护标识：
   - `AID=0` 为公共页，直接放行，不查询 PID，`matched_pid=0`。
   - 否则在 PID1–PID4 中查找首个 AID 相等的槽位（AID=0 的槽不参与匹配）。
   - 无匹配 → `AidMismatch`，任何访问类型均驳回。
   - 命中且为写操作、该槽置 Write-Disable → `WriteDisabled`，
     即便 AR 允许写入也驳回；读/执行不受影响。

当 `PSW.P=0` 时跳过第 4 步整段 PID 逻辑。注意 AR 自身的写禁止（类型无写位）
先于 PID 判定，返回 `TypeNotWritable`。

覆盖测试：`tests/test_pid_write_disable.cpp`。

## 5. 网关页受控提权

网关页（AR 类型 4–7）只能经 `gateway_enter()`（对应 GATEWAY 指令）进入：

- 非网关页 → `GatewayNotType4_7`。
- 仅当 `pl2 >= current_PL >= pl1` 时合法，成功后新特权级 = `pl1`
  （向更高特权、更小数值迁移）。
- 窗口外（`current < pl1` 或 `current > pl2`）→
  `GatewayPlWindowViolation`，且失败时不修改输出的目标特权级。

普通跳转/取指走 `ordinary_transfer()` 或 `check(..., Execute, ...)`：
遇到网关页一律 `GatewayOnNormalAccess`，特权级保持不变，杜绝借网关页降级提权。

覆盖测试：`tests/test_gateway.cpp`。

## 6. MTSP 与 SR5–SR7

`SpaceUnit::mtsp(index, value, current_pl)`：

- `index >= 8` → `InvalidSpaceRegister`；特权级非法 → `InvalidPrivilegeLevel`。
- 对 SR5、SR6、SR7，只要 `current_PL != 0` 即返回 `PrivilegedSrWrite`，
  寄存器保持原值不变；仅特权级 0 可写。
- SR0–SR4 在任意合法特权级均可写。

覆盖测试：`tests/test_mtsp.cpp`。

## 7. 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库以 OBJECT 库形式编译，警告开关 `-Wall -Wextra -Wpedantic -Werror`。
测试框架为零第三方依赖的最小断言注册器（`tests/test_framework.hpp`）。
