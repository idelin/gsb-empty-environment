# vdev_audit

`vdev_audit` 是一个零第三方依赖的 C++17 静态库，用于在导入不可信
OpenZFS 原始 vdev 镜像前执行离线防篡改审计。库仅依赖 C++17 标准库，内置
SHA-256、ZFS Fletcher-4、字节序安全解析以及 MOS 树遍历保护。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标为 `vdev_audit`，并提供 CMake alias
`vdev_audit::vdev_audit`。编译采用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## API

```cpp
#include "vdev_audit.h"

auto report = vdev_audit::audit(image.data(), image.size());
if (!report.ok) {
    for (const auto& finding : report.findings) {
        // finding.severity / finding.code / finding.message
    }
}
```

也可调用 `vdev_audit::audit_file(path, options)`。`AuditReport` 提供：

- 四份 Vdev Label 的扫描统计与全部 Uberblock 候选。
- 通过 `zio_eck_t` 校验的最高 `ub_txg` 活跃 Uberblock。
- 高于活跃 TXG 但校验失败的伪造候选列表。
- MOS 审计统计：间接块、数据块、已核验 DVA 副本数。
- 带稳定 `FindingCode`、镜像偏移、label/slot/DVA 编号和攻击者 TXG 的
  结构化告警。

## 审计范围

- 定位首部 L0/L1 与尾部 L2/L3 四份 256 KiB Label，扫描每个 Label 内
  `0x20000` 起的 128 KiB Uberblock 环，默认按 1 KiB 槽位、128 槽解析。
- 自动识别 Uberblock 的小端/大端魔数 `0x00BAB10C`，校验槽尾 40 字节
  `zio_eck_t`（魔数 `0x210DA7AB10C7A11`；整槽清零 `zec_cksum` 后计算
  SHA-256 或 Fletcher-4）。
- 解析 128 字节 `blkptr_t` 的 3 组 DVA、属性、256 位块校验和及 birth；
  物理偏移按 `0x400000 + (dva.offset << 9)` 计算。
- 强制 `psize <= asize`、未压缩时 `lsize == psize`、DVA vdev 匹配、
  区间不越界且不覆盖首尾 Label 保留区。
- 对每个非空 DVA 独立重算 Fletcher-4/SHA-256，并逐字节比较所有副本载荷。
- 从 `ub_rootbp` 读取 `objset_phys_t` 的 512 字节 `os_meta_dnode`，校验
  `dn_type == DMU_OT_DNODE (10)`、`dn_nblkptr <= 3`、`dn_nlevels` 与
  `dn_indblkshift`。
- 递归检查 MOS 间接树：`lvl` 逐层递减、子块
  `phys_birth <= parent.phys_birth <= ub_txg`，并用物理区间集合拦截自引用
  环路、兄弟节点交叉和任意跨节点重叠。

## 设计边界

- 静态库面向单 vdev 原始镜像；`AuditOptions::required_vdev` 默认是 0。
- MOS 元数据块必须是未压缩块（`comp == 2`），否则无法在不引入压缩库的
  前提下解析间接指针。普通数据块允许压缩，但仍核验其物理副本校验和与
  一致性。
- 嵌入式块指针与 gang 块不属于本审计器的 MOS 路径；遇到时会显式报错，
  不会静默跳过。
- `AuditOptions::max_tree_depth`、`max_blocks`、`max_findings` 用于限制
  恶意镜像导致的资源消耗。

## 测试

`tests/test_vdev_audit.cpp` 内置确定性的 ZFS 镜像生成器，不使用外部样本
或第三方测试框架，覆盖：

- 多版本 Uberblock、大小端、Fletcher-4/SHA-256、多层 MOS 合法镜像。
- 高 TXG 伪造 Uberblock 校验和篡改。
- DVA 越界与覆盖尾部 Label。
- 双 DVA 副本载荷不一致。
- 间接块指针自引用环路。
- 兄弟节点物理区间交叉重叠。
- 子块 `phys_birth` 超过父块。
- `psize/asize`、`lsize/psize` 几何破坏及非法 `os_meta_dnode`。
