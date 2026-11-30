# mountguard

`mountguard` 是一个可嵌入容器创建器的 C++17 挂载命名空间审计库。它把 mountinfo 风格的拓扑快照与待执行挂载操作序列放进同一个模拟器，检查路径规范化、挂载树完整性、Linux 传播语义和经典容器挂载逃逸。

库没有外部依赖，只安装公开头文件和静态库：

- `include/mountguard/types.hpp`：挂载标志、诊断与发现类型
- `include/mountguard/path.hpp`：绝对/相对路径、`.`/`..`、符号链接解析
- `include/mountguard/mount_tree.hpp`：挂载快照树与拓扑校验
- `include/mountguard/audit.hpp`：传播模拟和逃逸审计入口

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库目标和测试目标均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（GCC/Clang）。也可以直接链接：

```sh
c++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -Iinclude src/types.cpp src/path.cpp src/mount_tree.cpp src/audit.cpp \
  your_container_creator.cpp
```

安装后使用 `mountguard::mountguard` CMake 目标：

```cmake
find_package(mountguard CONFIG REQUIRED)
target_link_libraries(your_container_creator PRIVATE mountguard::mountguard)
```

## 快速使用

快照中的 `mount_id`/`parent_id` 是命名空间内 ID，`peer_group_id` 和
`master_id` 是传播组 ID；没有传播关系时使用 `0`。`master_id` 指向被订阅
（master）的 peer group，而不是某个 mount ID。

```cpp
#include "mountguard/audit.hpp"

using namespace mountguard;

NamespaceSpec host;
host.id = "host";
host.is_host = true;

MountEntry host_root;
host_root.mount_id = 1;
host_root.parent_id = 0;
host_root.peer_group_id = 1;  // host / is shared
host_root.mount_point = "/";
host_root.root = "/";
host_root.filesystem = "overlay";
host.mounts.push_back(host_root);

NamespaceSpec tenant;
tenant.id = "tenant-a";

MountEntry tenant_root;
tenant_root.mount_id = 10;
tenant_root.parent_id = 0;
tenant_root.master_id = 1;  // slave of host peer group 1
tenant_root.mount_point = "/";
tenant_root.root = "/";
tenant_root.filesystem = "overlay";
tenant.mounts.push_back(tenant_root);

MountEntry mask;
mask.mount_id = 11;
mask.parent_id = 10;
mask.mount_point = "/proc/sysrq-trigger";
mask.root = "/dev/null";
mask.filesystem = "devnull";
mask.flags = mount_flags::kReadOnly;
tenant.mounts.push_back(mask);
tenant.masked_paths.push_back("/proc/sysrq-trigger");

AuditOptions options;
AuditEngine engine({host, tenant}, options);
if (!engine.valid()) {
  // engine.diagnostics() 给出快照/路径错误
}

MountOperation op;
op.kind = OperationKind::kMount;
op.namespace_id = "tenant-a";
op.target = "/workspace";
op.filesystem = "tmpfs";
op.flags = mount_flags::kReadOnly | mount_flags::kNodev;

const OperationResult result = engine.apply(op);
if (!result.accepted || !result.findings.empty()) {
  // 本次操作被拒绝或触发了逃逸发现
}

const AuditReport report = engine.audit();
for (const Finding& finding : report.findings) {
  // finding.severity/code/namespace_id/path/detail
}
```

## 快照与路径

`MountTree::build` 会：

- 拒绝 `mount_id == 0`、重复 ID、缺失父挂载、父链环路、多个根和不可达孤儿；
- 把相对挂载点按 `PathNormalizerOptions::cwd` 规范化为绝对路径；
- 把 `root` 子路径按命名空间根 `/` 规范化；
- 通过可配置的符号链接表逐组件解析符号链接，检测超过 hop 上限的链接环；
- 保留同一挂载点的覆盖栈，`umount` 后重新暴露下层挂载。

路径规范化只做确定性解析，不访问真实文件系统。因此在生产采集端应先填入
实际符号链接表；未提供的链接不会被猜测。

## 传播语义

`AuditEngine` 用跨命名空间的 peer group 和有向 master/slave 关系模拟事件：

- `MS_SHARED`：同一 peer group 内的 mount 之间双向传播；
- `MS_SLAVE`：只从 `master_id` 指向的 peer group 单向接收，不向 master 回传；
- `MS_PRIVATE`：清空 peer/master 关系，不向任何命名空间传播；
- `MS_UNBINDABLE`：清空传播关系，并拒绝直接或递归绑定克隆。

挂载、重挂载和卸载事件都会产生 `PropagationEvent`。容器事件传播到 host 时
报告 `shared_peer_leak`，传播到其他租户时报告 `cross_tenant_leak`；host
事件传播到租户时默认可报告 `host_to_tenant_propagation`。静态审计还会报告
跨命名空间 peer group、悬空 master 和传播图环路。

## 逃逸检查

审计引擎覆盖以下缺陷：

- `sensitive_path_unmasked` / `sensitive_path_exposed`：`umount` 后暴露
  `/proc/sysrq-trigger`、`/proc/kcore`、`/proc/keys` 或 `/sys` 的 host 挂载；
- `read_only_bind_missing_remount`：绑定挂载请求了 `MS_RDONLY`，但缺少后续
  `MS_REMOUNT | MS_RDONLY`，实际 clone 仍可写；
- `remount_missing_flag`：重挂载操作缺少 `MS_REMOUNT`，不会改变访问标志；
- `pivot_old_root_not_detached`：`pivot_root` 后旧根仍存活，打开目录 fd 可绕过
  root 切换；
- `mask_not_effective`、`mask_shadowed`、`mask_bypassed_by_subpath`：
  遮罩不存在、被写覆盖，或遮罩目录下出现可写子挂载。

`pivot_root` 操作约定：`target` 是新根，`source` 是旧根；`detach == true`
表示对旧根执行 `MNT_DETACH` 等价清理。

## 接口约定

- `AuditEngine` 构造时验证所有命名空间；任一快照无效时 `valid()` 为 `false`，
  `apply()` 会拒绝操作。
- `apply()` 返回的操作级发现只包含本次调用新增的发现；`audit()` 返回累计发现
  与静态拓扑审计结果，并按代码/命名空间/路径/详情去重。
- `AuditOptions::sensitive_paths` 和 `masked_paths` 都先经过同一套路径规范化。
- 所有 ID 使用 `std::uint64_t`，`0` 是“无”的哨兵值。
- `MountState::visible` 表示当前是否是该挂载点最上层且可从命名空间根到达的实例。

## 测试

测试覆盖合法 shared/slave 隔离拓扑、shared peer 反向泄漏、slave 单向传播、
遮蔽路径解除、只读绑定缺少 remount、`pivot_root` 旧根未卸载、unbindable
拒绝绑定、masked path 子路径绕过和祖先覆盖可见性。当前共 15 个测试场景。
