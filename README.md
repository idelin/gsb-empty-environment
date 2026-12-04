系统级增量快照归档守护进程（类似 Borg/Restic 客户端文件树扫描与索引阶段）需要在高频变动的 POSIX 文件系统上安全构建一致的树状快照清单：扫描器必须严格遵守“单文件系统边界”（`one-file-system`，即遇到 `st_dev` 突变进入外部挂载点、虚拟 proc/sysfs 或绑定挂载时立刻截断不越界），准确识别同一设备内多路径指向同一 `(st_dev, st_ino)` 的硬链接集合（首条路径记录完整文件元信息与内容引用，其余共享硬链接记录为对主路径的链接引用且在最后一条硬链接被删前精确追踪引用计数变化），同时针对并发篡改场景（扫描途中有人将子目录偷换成符号链接企图诱使遍历跳出根目录，即 TOCTOU 目录逃逸攻击），采用逐级目录句柄锚定打开策略确保所有相对路径解析死锁在起始根目录下并记录精确的跳过审计条目，还要对符号链接环路和超长路径做好显式状态返回。请为备份存储代理实现可嵌入的 C++17 安全目录树扫描、硬链接图归并与边界隔离索引库（仅用标准库与 POSIX 抽象接口或标准文件系统，通过 `-Wall -Wextra -Wconversion -Werror`）。库需实现：基于 `(dev, ino)` 的硬链接等价类归并与确定性主条目选举算法、严格单设备 `st_dev` 挂载点隔离与路径分量逐跳验证防符号链接越界机制（可注入模拟 VFS 触发并发篡改竞态）、以及与上一次快照比对的增量变更分类器（新增/内容或元数据变化/硬链接迁移/删除）。通过并发符号链接替换劫持模拟、跨虚拟挂载点过滤与多硬链接交叉增删快照对拍验证安全性与一致性。

---

# snapshot_scan — 安全目录树扫描 / 硬链接图归并 / 边界隔离索引库

可嵌入的 C++17 静态库，仅依赖 C++ 标准库与 POSIX 接口（Linux 后端），无第三方依赖。所有目标均以
`-Wall -Wextra -Wconversion -Werror` 构建，干净通过。

## 构建与验证

```bash
cmake -S . -B build
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
# 一键：配置 + 严格构建 + CTest + CLI 冒烟（含私有命名空间真实挂载测试）
bash scripts/validate.sh
```

- `ss_tests`：31 个测试用例的单一测试二进制（自研最小断言框架，无需 gtest）。
- `ss_real_mount_test`：在 `unshare -m -r` 私有用户/挂载命名空间内用真实 `mount(2)` 创建
  tmpfs 与绑定挂载，验证真实 `st_dev` 边界与 `/proc/self/mountinfo` 同设备 bind 策略；
  环境不支持时返回 77，CTest 记为 Skipped。
- `ss_scan_cli <root> [--no-hash] [--max-depth N] [--mountinfo] [--show-links] [--show-audit]`。
- `ss_quickstart`：`examples/quickstart.cpp` 的可运行用法示例。

## 安全模型

- **逐级句柄锚定**：根以 `O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC` 打开；每层下降使用
  `openat(parent_fd, name, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)`，子项元数据使用
  `fstatat(..., AT_SYMLINK_NOFOLLOW)`，内容读取使用 `openat(..., O_NOFOLLOW)`。
  遍历中不存在任何绝对路径解析，目录名来自 `getdents/readdir` 且排除 `.`/`..`，
  因此 TOCTOU 把目录偷换成符号链接时，`stat→open` 窗口内的替换会被 `ELOOP/O_NOFOLLOW`
  拒绝并记录 `race_symlink_hijack` 审计；窗口前替换则按符号链接叶子索引（不跟随）。
- **单文件系统边界**：根设备 `st_dev` 记录为基准；任何目录子项 `st_dev` 不同
  （proc/sysfs/tmpfs/外部挂载/跨设备 bind）立即截断，目录条目保留并标记 `descent_blocked`，
  产生 `cross_device_boundary` 审计（含 root/child dev 号）。
- **挂载表策略**：`IMountBoundaryPolicy` 可注入；内置 `ProcMountBoundary` 解析
  `/proc/self/mountinfo`（含 `\040` 等八进制转义解码），能隔离 `st_dev` 无法区分的
  同设备绑定挂载；`InMemoryMountBoundary` 供模拟 VFS 与测试使用。
- **逐跳路径守卫**：`resolveJailed()` 提供显式状态 `SymlinkLoop`（环路 `(dev,ino)` 去重 +
  跳数预算）、`NameTooLong`、`PathTooLong`、`PathTooDeep`、`SymlinkEscape`（`..` 越根）、
  `NotDirectory`、`NotFound` 等；监禁语义下绝对符号链接目标被重定基到锚定根。
- **审计链**：每个 `AuditEvent` 带单调 `seq`、`AuditCode`、`ScanStatus`、根相对路径、
  细节与原始 `errno`，可直接作为跳过审计条目。

## 硬链接图归并与选举

- 以 `makeClassId(dev, ino)` 为等价类键；`buildHardlinkClasses()` 归并全部路径，
  选举规则为**字节序最小根相对路径**（全序、与遍历/创建顺序无关；DFS 排序首见路径与之相同）。
- 主条目承载完整 `FileStat` 与 SHA-256 内容引用（`Sha256` 自实现 FIPS 180-4，
  含已知向量与百万 `a` 向量测试）；其余路径 `is_primary=false` 并指向 `primary_path`。
- 每个类记录 `stat_nlink`（inode 权威链接数）与 `observed_link_count`（快照内观察路径数）
  及 `nlink_matches_observed`，精确表达根外链接等引用计数差异。

## 增量分类器

`diffSnapshots(old, new, options)` 为纯函数，输出 `ChangeSet`：
- 路径级 `PathChange.kind`：`Added` / `Deleted` / `ContentChanged`（SHA-256 或大小+mtime 回退）
  / `MetadataChanged`（mode/uid/gid/mtime/symlink_target/type 等字段级差异）
  / `HardlinkMigrated`（同路径主条目角色翻转，优先级内容 > 硬链接角色 > 元数据）。
- 类级 `HardlinkChange`：`Appeared` / `Disappeared`（最后一条链接消失）/
  `PrimaryMigrated`（确定性主条目迁移，含 old/new primary）/ `TopologyChanged`
  （链接增删集合）/ `RefcountChanged`，并给出 `links_added`、`links_removed`、
  `old/new_observed_links`、`old/new_stat_nlink`。

## 可注入 VFS 与对拍

- `IVfs` 是句柄化抽象（`openRoot/statChild/openChildDir/listChildren/readSymlink/readRegularFile`），
  同一扫描器运行于 `PosixVfs`（真实 fd）与 `SimVfs`（内存树：共享 `SimInode` 的真硬链接、
  每子树 `dev`、DSL 建树种树、增删改/重命名/换符号链接等变异 API）。
- `SimVfs::addHook(HookPoint, path, action, one_shot)` 在
  `StatChild/OpenChildDir/ListChildren/ReadRegular` 插入确定性竞态脚本，
  精确复现“lstat 为目录、open 前被偷换为符号链接”的 TOCTOU 窗口。
- `tests/test_diff.cpp` 用独立 oracle（直接遍历 `SimVfs`  ground truth 的朴素 map 实现）
  对 40 个随机种子 × 25 步交叉增删改做逐路径/逐类对拍，分类结果与计数完全一致。
- `tests/test_concurrent_hijack.cpp` 用真实线程以 ~1ms 节拍反复把目录在真实目录与
  指向外部的符号链接之间原子切换，主线程连续扫描 8000+ 次，断言无越界路径、无崩溃、
  恢复后树一致。

## 目录布局

- `include/snapshot_scan/`：公开头（`types/status/vfs/scanner/hardlinks/diff/path_guard/
  sha256/mount_policy/mountinfo/paths/posix_vfs/sim_vfs`）。
- `src/`：对应实现；`PosixVfs` 仅在该 TU 使用 POSIX 头。
- `tests/`：框架与全部测试；`tests/test_real_mount.cpp` 为独立挂载测试二进制。
- `tools/ss_scan_cli.cpp`、`examples/quickstart.cpp`、`scripts/validate.sh`。

## 最小用法

```cpp
#include "snapshot_scan/posix_vfs.hpp"
#include "snapshot_scan/scanner.hpp"
#include "snapshot_scan/diff.hpp"

ss::PosixVfs vfs;
ss::ScanConfig cfg;                 // 默认 one_file_system=true, SHA-256 开启
cfg.mount_policy = std::make_shared<ss::ProcMountBoundary>(
    ss::ProcMountBoundary::loadFromProcSelf()); // 可选：同设备 bind 隔离
ss::ScanResult current = ss::scanTree(vfs, "/srv/backup-root", cfg);
ss::ChangeSet delta = ss::diffSnapshots(previous_snapshot, current.snapshot);
```
