# fusefs — 零依赖 C++17 用户态文件系统核心层

可嵌入的 VFS 目录树 + Inode 生命周期管理库，模拟 FUSE 守护进程在内核 VFS
与后端块存储之间需要维护的全部元数据与计数。仅依赖 C++17 标准库。

## 目录结构

- `include/fusefs/vfs_core.hpp` — 完整公共接口（也可纯头文件方式直接包含）。
- `src/vfs_core.cpp` — 同名实现；编译为静态库 `libfusefs.a`，并提供
  `fusefs_version()` 锚点符号。
- `tests/test_vfs_core.cpp` — 零依赖断言框架与 10 个测试组、133 项断言。
- `CMakeLists.txt` — `fusefs_headers`（INTERFACE 库）、`fusefs`（静态库）、
  `test_vfs_core`（CTest）三个目标。

## 三套独立计数

每个 Inode 同时维护三个互不混用的计数器，只有三者**同时归零**才调用后端
回收回调 `ReclaimCallback`，从生命周期表摘除并释放数据块：

- `nlink`：磁盘硬链接数，等于指向该 Inode 的目录项数（目录按 POSIX 计入
  `.` 与子目录的 `..`，即 `2 + 子目录数`）。
- `lookup_cnt`：内核 dentry 缓存引用。`LOOKUP`/`CREATE`/`MKDIR`/`SYMLINK`
  各递增一次，`LINK` 再递增一次；由 `FORGET(nlookup)` 或 `BATCH_FORGET`
  递减。`nlookup > lookup_cnt` 的非法减扣返回 `EINVAL` 且不动状态。
- `open_fh_cnt`：活跃句柄数，`open()` 递增、`release()` 递减。

孤儿语义：`unlink`/覆盖摘除使 `nlink==0` 时，只要仍有句柄或缓存引用，
Inode 与其数据保留且经原句柄可读可写；最后一个 `release` 或最后一次
`FORGET` 令三计数归零的**同一瞬间**触发一次回收回调。

`BATCH_FORGET` 采用两阶段提交：先校验全部 `(ino, nlookup)`，任一项非法
（`ENOENT`/`EINVAL`）则整批拒绝、不修改任何计数；全部合法后统一扣减并
延迟到批次末尾再回收，避免回调观察到半应用状态。

## rename 原子语义

`rename(old_dir, old_name, new_dir, new_name, flags)`，所有校验在任何树
变更之前完成，失败保证目录树零破坏。

- 默认（`flags==0`）：目标不存在即移动；目标为文件则覆盖（受害 Inode 走
  孤儿/回收流程）；禁止文件↔目录互覆（`EISDIR`/`ENOTDIR`）；禁止覆盖非空
  目录（`ENOTEMPTY`）；同 Inode 硬链接改名按 POSIX 返回成功且无操作。
- `RENAME_FLAG_NOREPLACE`：目标存在即 `EEXIST`。
- `RENAME_FLAG_EXCHANGE`：两方必须都存在（否则 `ENOENT`），原子交换两个
  dentry 背后的 Inode（名字保持不变）；目录互换时同步交换父指针，父目录
  `nlink` 守恒；文件与目录互换被拒。
- 两个 flag 同时置位或出现未知位返回 `EINVAL`。

防环：默认移动目录时沿 `parent` 链检测目标是否为源自身或其后代；
EXCHANGE 涉及两个目录时做双向祖先-后代判定。命中即 `EINVAL`，且因校验
前置而不产生任何破坏。

注：常量命名为 `RENAME_FLAG_NOREPLACE`/`RENAME_FLAG_EXCHANGE`，因为 glibc
头文件已将 `RENAME_NOREPLACE` 等定义为宏，数值与内核 UAPI 一致。

## 关键设计

- Inode 表与句柄表使用 `std::map`：节点引用/指针在其它键插入删除时保持
  稳定，rename 在持有 `Inode&` 期间可安全继续查表。
- 错误统一以抛 `fusefs::FsError`（继承 `std::system_error`）报告，
  `code().value()` 即 POSIX errno。
- 非线程安全；真实 FUSE 守护进程自行加锁或串行化请求。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

全部目标以 `-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion
-Werror` 编译，零告警。纯头文件嵌入只需加入 `include/` 路径并包含
`fusefs/vfs_core.hpp`；链接静态库则使用 `fusefs` 目标。

## 测试覆盖

- 三计数生命周期与非法 FORGET 减扣拒绝。
- 孤儿文件延迟回收的精确触发点（先 release 后 forget、先 forget 后 release
  两种顺序），以及回收前数据可读写。
- BATCH_FORGET 原子性与回收。
- 默认 rename 覆盖规则、同 Inode 无操作、空目录覆盖的孤儿回收。
- NOREPLACE、EXCHANGE 文件互换与跨目录目录互换（父指针、`nlink` 守恒）。
- 祖先-后代移动与互换的防环拦截及零破坏校验。
- 非空 rmdir（`ENOTEMPTY`）、`nlink` 结构守恒、符号链接与硬链接限制。
