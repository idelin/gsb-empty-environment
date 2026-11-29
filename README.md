# landlock_verify

面向隔离构建沙箱、多租户插件宿主等场景的 C++17 Landlock 策略预检库。它在调用
`landlock_restrict_self()` 之前，对多层 Landlock 规则集与虚拟挂载拓扑做权限收敛、
rename/link 复检和静态逃逸审计。

该库是纯头文件接口，零第三方依赖，只提供策略与文件系统模型，不代替调用方执行
Landlock 系统调用。测试目标在
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 下零告警编译。

## 能力

- 建模最多 16 层嵌套规则集，支持 Landlock ABI v1-v5 的全部文件权限位及
  `BIND_TCP`/`CONNECT_TCP`。
- 校验 ABI 可用位、`allowed_access ⊆ handled_access_fs`、锚点存在且为目录。
- 精确保留“未纳入 `handled_access_fs` 的权限位在本层不受限制”的内核语义。
- 在显式目录树、符号链接、bind-mount、overlay 上解析绝对路径并记录完整父链。
- 单层按匹配祖先规则做按位并集（OR），跨层做交集（AND）；`convergence_trace()`
  给出逐层收敛过程。
- 对跨目录 `rename`/`link` 执行 REFER 双路径校验：源父目录与目标父目录均需授权
  `REFER`，源目录项删除/目标目录项创建权限也需满足，且目标有效权限不得包含源
  路径未授予的权限。
- 静态审计 rename 提权、symlink 越界、bind/overlay 越界、ABI 降级漏控以及嵌套层
  `handled_access_fs` 遗漏。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

接口目标为 `landlock_verify::landlock_verify`：

```cmake
add_subdirectory(path/to/landlock_verify)
target_link_libraries(your_target PRIVATE landlock_verify::landlock_verify)
```

也可直接使用头文件：

```sh
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
    -Iinclude your_policy.cpp
```

## 快速开始

```cpp
#include <landlock_verify/landlock_verify.hpp>

namespace lv = landlock_verify;

int main()
{
    lv::VirtualFileSystem vfs;
    const lv::NodeId sandbox = vfs.add_directory_path("/sandbox");
    vfs.add_file_path("/sandbox/work/output.o");

    const lv::FsMask allowed = lv::mask_of({
        lv::FsAccess::ReadFile,
        lv::FsAccess::WriteFile,
        lv::FsAccess::ReadDir,
    });

    lv::Policy policy;
    policy.layers.push_back(lv::make_layer(
        5U, lv::kAllFsAccess, {lv::beneath(sandbox, allowed)}));

    const lv::PolicyVerifier verifier(policy, vfs);
    if (!verifier.validation().ok()) {
        // 拒绝编译策略：ABI 位越界、allowed_access 越界或锚点非法。
        return 1;
    }

    const lv::AccessDecision write =
        verifier.check_path("/sandbox/work/output.o", lv::bit(lv::FsAccess::WriteFile));
    if (!write.allowed) {
        return 2;
    }

    const lv::AuditReport report = verifier.audit();
    return report.safe() ? 0 : 3;
}
```

## 权限语义

对某一权限位 `b` 和某一层 `L`：

- 若 `b ∉ L.handled_access_fs`，`L` 不限制 `b`，结果视为放行。
- 若 `b ∈ L.handled_access_fs`，只有至少一条匹配的 `path_beneath` 规则包含 `b`
  才在 `L` 中放行；匹配规则之间取 OR。
- 最终有效权限是所有层的 AND。`convergence_trace()` 的结果按层单调不增。

一条规则匹配目标路径的条件是锚点同时位于可见命名空间父链和每条挂载 backing
父链中。这样，`/sandbox` 下的 bind-mount 即使从 `/etc` 映射而来，也不能仅凭
`/sandbox` 的规则获得授权；只有同时覆盖可见路径与 backing 来源的公共授权锚点
才有效。overlay 的上、下层同样作为 backing 链核验。

`handled_access_net` 遵循同样默认拒绝模型。由于本库只建模 `path_beneath` 文件
规则，没有网络 allow 规则；任一层的 handled 网络位都会使 `check_network()` 拒绝
该位，未 handled 的网络位则保持放行。

路径解析支持绝对路径、`.`、`..`、相对/绝对符号链接，符号链接最多展开 40 层。
overlay 视图按 upper 优先、lower 回退解析；同名的 upper/lower 目录会合并。

## REFER 复检

`check_rename()` 与 `check_link()` 对跨目录操作执行：

1. 源父目录具备 `REFER`；
2. 目标父目录具备 `REFER`；
3. rename 源父目录具备 `REMOVE_FILE`/`REMOVE_DIR`，目标父目录具备
   `MAKE_REG`/`MAKE_DIR`；
4. link 的目标父目录具备 `MAKE_REG`；
5. 目标父链有效掩码必须满足 `destination ⊆ source`；否则返回
   `PermissionEscalation`。

同目录 rename 不要求 `REFER`，也不存在跨子树收敛比较。

## 审计代码

| 代码 | 含义 |
| --- | --- |
| `RenameEscalation` | 存在跨目录移动后获得源路径不具备权限的组合 |
| `SymlinkEscape` | 符号链接解析到敏感路径或原授权子树之外 |
| `BindMountEscape` / `OverlayEscape` | 挂载 backing 路径不在挂载点授权子树内 |
| `SensitivePathReachable` | 策略显式授予 `/etc/shadow`、`/proc/self/mem` 等敏感路径权限 |
| `AbiMissingRefer` | ABI < 2，无法处理 `REFER` |
| `AbiMissingTruncate` | ABI < 3，`TRUNCATE` 默认放行 |
| `AbiMissingIoctlDev` | ABI < 4，`IOCTL_DEV` 默认放行 |
| `HandledBitOmission` | 某层遗漏其他层已处理的高危权限位 |
| `InvalidPolicy` | 策略校验失败，不能安全编译 |

`AuditOptions` 可关闭单项检查、追加宿主敏感路径，或限制 rename 静态枚举次数。
`AuditReport::safe()` 仅在不存在 `Error`/`Critical` 时返回 true。

## 测试覆盖

`tests/landlock_verify_test.cpp` 为自包含测试，不需要测试框架，覆盖：

- 多层规则集 AND 收敛、单调性与层内祖先规则 OR；
- 合法子树读写放行，以及未 handled 权限默认放行；
- rename/link 向宽松目录逃逸拦截与合法同目录 rename；
- bind-mount、overlay、符号链接越界阻断；
- ABI v2 下 `TRUNCATE`/`IOCTL_DEV` 默认放行及静态检出；
- `allowed_access` 越出 `handled_access_fs`、ABI v1 使用 `REFER` 的校验错误；
- 嵌套层遗漏 `handled_access_fs` 位；
- 16 层上限、网络 handled 位及路径规范化/相对符号链接解析。
