# QNX6 Power-Safe 离线核验库

面向车规/工业实时操作系统宿主的只读准入审计库。输入原始 QNX6 Power-Safe
镜像，输出可机器处理的问题清单；不挂载镜像、不修改镜像，也不依赖外部库。

## 已覆盖的检查

- 主超级块固定位于 `0x2000`，备超级块位于文件末尾倒数 `0x1000`。
- 按小端序解析 `qnx6_super_block`，校验魔数 `0x68191122`。
- 对超级块字节区间 `[8, 512)` 计算 QNX6 大端 CRC-32BE，多项式
  `0x04C11DB7`，初值为 0。
- 校验 64 位提交序号、512..4096 的 2 的幂块大小、inode/block 数量和三棵
  根节点。
- 仅在 CRC、魔数、字段和树层级均有效时择优选主/备超级块；相同序号但内容
  不同视为回退歧义并拒绝。
- 遍历 Inode、Bitmap、Longfilename 三棵固定 16 指针间接树，支持 0..6 级。
- 识别 `0xFFFFFFFF` 空洞，拦截越界块、与保留区重叠的块、重复块、祖先环、
  跨层环和遍历预算耗尽。
- 通过全局块所有权表检出活跃文件之间、文件与元数据树之间、不同元数据树之间
  的物理块重叠。
- 展开 Bitmap 树并按低位优先解释分配位，检出活跃文件引用空闲块。
- 检查目录项、长文件名槽位边界、目录硬链接环和 `..` 父链环。

## 构建

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

也可直接把 `include/qnx6_audit.hpp`、`src/qnx6_audit.cpp` 加入既有工程。
库只使用 C++17 标准库。

## API

```cpp
#include "qnx6_audit.hpp"

qnx6::AuditOptions options;
options.check_bitmap = true;
options.check_directories = true;

qnx6::AuditReport report = qnx6::audit_file("disk.img", options);
if (!report.ok()) {
    for (const qnx6::Finding& finding : report.findings) {
        // finding.code / severity / image_offset / block / inode / detail
    }
}
```

内存镜像可直接调用：

```cpp
qnx6::AuditReport report =
    qnx6::audit_image(bytes.data(), bytes.size(), options);
```

`AuditReport::selected` 保存被选中的超级块及其根节点。即使某一候选超级块
损坏，只要另一份有效且无其他致命问题，审计仍可成功；损坏候选会保留为
warning。出现任一 `Severity::error` 时 `ok()` 返回 false。

## 磁盘布局约定

- 物理块 0 位于 `0x3000`，即 8 KiB 引导区加 4 KiB 主超级块保留区之后。
- 块 `n` 的物理偏移为 `0x3000 + n * s_blocksize`。
- 文件系统块区间不得越过卷尾倒数 4 KiB 的备超级块保留区。
- 根节点偏移：Inode `72`、Bitmap `152`、Longfilename `232`，每个根节点
  80 字节。
- inode 为 128 字节，inode 编号从 1 开始，编号 `n` 对应 `.inodes` 文件
  内第 `n - 1` 个槽位；目录项为 32 字节；长文件名槽位按块号索引，槽内
  前 2 字节为小端长度。

## 测试

`tests/qnx6_audit_tests.cpp` 通过内存合成镜像覆盖：

- 双超级块 CRC 损坏后的择优回退；
- 相同提交序号但内容不一致的歧义拒绝；
- 三级间接 Inode 树合法遍历；
- 间接块自环拦截；
- 跨文件物理块重叠；
- 元数据树物理块交叉占用；
- 活跃文件引用空闲位图块；
- 合法及越界长文件名槽位；
- 目录硬链接环。
