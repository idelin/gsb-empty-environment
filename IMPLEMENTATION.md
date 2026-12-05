# Jail Tree Policy Component

`include/gsb/jail_tree.hpp` 是头文件式、C++20、仅使用 C++ 标准库的 FreeBSD Jail 分层囚笼仿真组件。它不访问真实内核、文件系统或网络，可直接嵌入策略仿真宿主。

## 文件

- `include/gsb/jail_tree.hpp`：`gsb::jail::JailTree`、`Prison`、能力位、路径规范化和裁决接口。
- `tests/test_jail_tree.cpp`：零依赖断言测试，当前包含 273 项检查。
- `examples/basic_usage.cpp`：创建嵌套 Jail、跨层裁决、securelevel 门控和路径拦截示例。
- `CMakeLists.txt`：C++20 `gsb_jail_tree` INTERFACE 库、CTest 和示例目标。

## 构建

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/jail_tree_demo
```

本环境使用 Command Line Tools 的实际编译器验证：

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
```

## 安全不变量映射

| 需求 | 实现位置 | 测试 |
| --- | --- | --- |
| `prison0` JID=0、唯一非零 JID、父节点、规范化 `pr_path` | `JailTree` 构造函数、`create_locked()`、`normalize_lexical_path()` | `test_root_and_path_normalization`、`test_unified_jail_set_api` |
| 全祖先链 `children.cur < children.max`，含间接后代 | `validate_create_config_locked()` 遍历 `ancestor_chain_locked(parent)` | `test_ancestor_chain_quota_and_rollback` |
| 创建后递增全链路计数，销毁叶子时回退 | `create_locked()`、`destroy_jail()` | 配额、复用和销毁回退断言 |
| 无进程且无子 Jail 才可回收 | `destroy_jail()`、`register_process()`、`child_jails_locked()` | `test_destruction_requires_leaf_and_no_processes` |
| `child.pr_allow` 是父级有效授权子集；挂载子位依赖 `allow.mount` | `validate_allow_subset()`、`validate_create_config_locked()`、`update_jail_locked()` | `test_allow_subset_dependency_and_cascade_revoke` |
| 祖先收回能力后级联压制后代 | `effective_allow_locked()` 对根到节点位图取交集；`is_allowed()` 使用有效值 | `test_allow_subset_dependency_and_cascade_revoke`、`test_root_revoke_cascades_to_entire_subtree` |
| securelevel 范围、父级下界、只升不降、UID0 无绕过 | `valid_securelevel()`、`change_securelevel()`、`update_jail_locked()` | `test_securelevel_monotonicity_and_parent_floor`、`test_root_minus_one_configuration_and_missing_jail` |
| `>=1` 拦截不可变标志清除和裸设备写 | `immutable_flag_clear_blocked()`、`check_clear_immutable_flags()`、`check_bare_device_write()` | `test_securelevel_behavior_gates` |
| `>=2` 禁止挂卸载 | `mount_operation_blocked()`、`check_mount()`、`check_unmount()` | 同上及能力位测试 |
| `>=3` 锁定防火墙变更 | `firewall_change_blocked()`、`check_firewall_change()` | 门控和根等级级联测试 |
| `prison_check` 仅自身或严格祖先放行 | `JailTree::prison_check()` 使用目标节点祖先链 | `test_prison_check_tree_signal_ptrace_and_visibility` |
| 阻断信号、`ptrace`、跨 Jail 进程可见性 | `check_signal()`、`check_ptrace()`、`visible_processes()` | 树矩阵、错误码和 PID 集合断言 |
| 阻断 `..` 逃逸 `pr_path` | `resolve_jail_relative_path()`、`is_path_within()`、`resolve_jail_path()` | `test_pr_path_traversal_interception` |

## API 约定

错误接口返回 `std::error_code`，并使用 `std::generic_category()` 与 POSIX errno 数值：

- `EPERM`：策略拒绝、能力越权、securelevel 降级或路径逃逸。
- `EINVAL`：非法 securelevel、未知能力位或非绝对路径。
- `ENOENT`：Jail 或进程不存在。
- `EEXIST`：显式 JID 或 PID 重复。
- `EDQUOT`：祖先链上的 `children.max` 配额触顶。
- `EBUSY`：销毁目标仍有进程或子 Jail。

另有自由函数 `gsb::jail::jail_set(tree, operation, config)`，返回 `0` 或 errno 数值，贴近 `jail_set(JAIL_CREATE)` / `jail_set(JAIL_UPDATE)` 系统调用术语。

## 语义说明

- `Prison.pr_allow` 保存该 Jail 的请求/配置位图；`JailTree::effective_allow(jid)` 返回根到该 Jail 所有 `pr_allow` 的交集。因此祖先动态收窄后，即使后代记录中仍保留原 bit，有效裁决也会立即被压制。
- `JailTree::effective_securelevel(jid)` 取祖先链最高值，对应 FreeBSD “Jail 不会低于父系统，系统等级提高后 Jail 至少同样安全”的规则。
- 路径检查是词法规范化和根边界检查，覆盖 `./`、重复斜杠、绝对虚拟路径和 `..`；组件不解析真实符号链接，适合确定性策略仿真。
- 每个 `JailTree` 内部使用 `std::mutex` 串行化公开生命周期和裁决操作；单次复合检查与后续操作之间不构成跨调用事务。

## 验证记录

- Clang 21 以 `-std=c++20 -Wall -Wextra -Wpedantic -Werror` 编译测试和示例通过。
- 直接运行单元测试：`273 checks, 0 failures`。
- CMake 构建并执行 CTest：`1/1 tests passed`。
- `-fsanitize=address,undefined` 构建并运行全部测试通过。
