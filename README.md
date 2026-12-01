# OCI Layer VFS

一个零外部依赖的 C++17 内存 OCI 镜像层合成库。库按层序合并 tar 风格元数据条目，生成规范化虚拟目录树，并提供可复现摘要和反向增量 Diff。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `oci_vfs`，CMake 别名 `oci_vfs::oci_vfs`。编译选项固定包含
`-std=c++17 -Wall -Wextra -Wconversion -Werror`。

## 快速使用

```cpp
#include <cassert>
#include "oci_vfs/oci_vfs.h"

oci_vfs::Layer base;
base.add_directory("etc", 0755);
base.add_file("etc/old", "old data", 0644, 1000, 1000);
base.add_file("bin/tool", "payload", 0755);
base.add_hardlink("bin/tool-hardlink", "bin/tool");

oci_vfs::Layer update;
update.add_whiteout("etc/old");
update.add_file("etc/new", "new data", 0600, 0, 0);

oci_vfs::Vfs tree = oci_vfs::Vfs::from_layers({base, update});
assert(tree.at("etc/new").content == "new data");
assert(!tree.digest().empty());

oci_vfs::Vfs desired = /* ... */;
oci_vfs::Layer delta = oci_vfs::diff(tree, desired);
tree.apply(delta);
assert(tree.equivalent(desired));
```

## API

- `Entry` 描述一个 tar 风格条目：路径、类型、权限、uid/gid、内容、链接目标及设备号。
- `Layer::add_whiteout(path)` 生成 `.wh.<name>`；`Layer::add_opaque(dir)` 生成
  `.wh..wh..opq`。也可以直接添加带有这些保留文件名的条目。
- `Vfs::apply(layer)` 原子地应用一层；遇到无效条目或路径逃逸时原树不受影响。
- `Vfs::find/at/exists/entries` 访问规范树；路径均为不含前导 `/` 的相对规范路径。
- `Vfs::resolve(path, follow_final)` 提供根内 POSIX 风格符号链接解析，越界抛
  `PathEscapeError`。
- `Vfs::digest()` 生成规范化目录树摘要；`Layer::digest()` 生成层条目清单摘要。
- `Vfs::equivalent(other)` 比较类型、权限、uid/gid、内容 SHA-256、符号链接、
  设备号及硬链接分组的精确等价关系。
- `diff(base, target)` 返回最小化增量层，可直接 `apply` 到 `base`。

`Node::content_hash` 为普通文件内容的十六进制 SHA-256。`Vfs::digest()` 和
`Layer::digest()` 返回带 `sha256:` 前缀的摘要，不依赖 inode 分配顺序或条目输入
顺序。层摘要描述规范化条目清单，而不是某个具体 tar 字节流。

## 合并语义

- 白名单文件只删除下层目标；同层中同名的新条目始终保留。
- 不透明标记清除目标目录的所有下层后代，保留目录节点本身及同层新条目；支持嵌套目录。
- 硬链接按 inode 组建模。上层覆盖或删除原目标只影响该路径，已有硬链接继续持有旧
  inode 的内容与元数据；反向 Diff 会重连或拆分硬链接组以匹配目标。
- 非目录条目替换同路径目录时隐式删除整个下层子树；目录替换非目录时创建目录。
- 路径中的 `..`、绝对层路径以及解析到虚拟根之外的相对/绝对符号链接目标均被拒绝。
- 缺失的父目录以 `0755`、uid/gid 0 隐式创建，保证层和 Diff 的确定性。

## 测试覆盖

单元测试包含 SHA-256 向量、层序合并、单文件白名单、嵌套不透明目录、跨层硬链接在
目标覆盖/删除后的 inode 语义、文件类型替换、路径逃逸拒绝、元数据等价、硬链接组
重连与拆分、Diff 最小化，以及固定随机种子下的双向 Diff-Apply 往返守恒。
