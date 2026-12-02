# QCOW2 安全结构检测库（C++17，零外部依赖）

面向云平台镜像准入控制面的可嵌入库：在租户上传的 QEMU QCOW2（v2/v3）镜像
交给宿主机 `qemu-img` 或块设备驱动**之前**，对二进制结构做强约束解析与攻击
检测，覆盖宿主机文件读取、映射表自引用/元数据重叠、共享簇伪造引用计数、
压缩描述符与 TLV 长度整数溢出等高危路径。

- 仅使用 C++17 标准库（`<cstdint>`/`<vector>`/`<map>`/`<set>`/`<fstream>` 等），无任何第三方依赖。
- 全部多字节整数按大端序读取，所有表项/区间访问均带边界与溢出检查。
- 检测采用 fail-closed 策略：无法安全解析的结构一律产出阻断级 finding。
- 只做结构审计，不解压、不执行镜像内任何数据，避免解压炸弹与解析器击穿。

## 导出 API

头文件 `include/qcow2_inspector.hpp`，核心类型同时位于 `namespace qcow2` 与
全局命名空间（`using` 别名），即任务要求的四个导出名可直接使用：

- `Qcow2Inspector`：无状态、线程安全的检测器；`inspect(const uint8_t*, size_t)`、
  `inspect(const std::vector<uint8_t>&)`、`inspectFile(path)`、`static isQcow2(...)`。
- `Qcow2Policy`：策略开关（是否默认阻断一切非空 backing、已知特性位掩码、
  是否审计扩展/引用计数、阻断严重度阈值、finding 上限等）。
- `Qcow2Finding`：单条发现，含 `code`（`Qcow2FindingCode`）、`severity`
  （`Info/Low/Medium/High/Critical`）、人类可读 `message`、精确的
  `cluster_index`、`file_offset`、`expected`/`actual` 差异值。
- `Qcow2Report`：完整报告（头部信息、扩展列表、引用计数审计统计、findings），
  提供 `accepted()`（无 ≥ `block_severity` 的发现）、`has/code/find`、
  `count`、`exitCode()`（0 接受 / 1 阻断 / 2 I/O 错误）与 `summarize()`。

```cpp
#include "qcow2_inspector.hpp"

qcow2::Qcow2Policy policy;            // 默认：任何非空 backing_file 均阻断
qcow2::Qcow2Inspector inspector(policy);
qcow2::Qcow2Report report = inspector.inspectFile("tenant-disk.qcow2");

if (!report.accepted()) {
    for (const auto& f : report.findings) {
        std::cerr << qcow2::Qcow2SeverityName(f.severity) << ' '
                  << qcow2::Qcow2FindingCodeName(f.code)
                  << " cluster=" << f.cluster_index << " " << f.message << '\n';
    }
    // 准入服务据此拒绝镜像并回传精确原因/簇索引。
}
```

命令行工具：

```bash
cmake --build build -j
./build/qcow2-inspect [--allow-any-backing] /path/to/image.qcow2 [more.qcow2 ...]
```

## 构建与测试

需要支持 C++17 的编译器（Apple Clang / GCC / Clang）与 CMake ≥ 3.16。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或直接运行测试二进制：
./build/qcow2_security_tests
```

目标：

- `qcow2_security`：静态库（`include/` 为 PUBLIC 包含目录，可直接嵌入）。
- `qcow2-inspect`：CLI 冒烟工具。
- `qcow2_security_tests`：零依赖单元测试（自带极简测试注册/断言框架与
  QCOW2 合成镜像构造器，`add_test` 注册到 CTest）。

> 备注：在部分最小化 macOS 沙箱中 `/usr/bin/ar` 是指向缺失 Xcode 的
> xcode-select 垫片；`CMakeLists.txt` 会在检测到该情况时自动改用
> `/Library/Developer/CommandLineTools/usr/bin/ar`（其他平台不受影响）。

## 检测规则与 Finding 对照

| 任务规则 | 实现要点 | 主要 FindingCode |
| --- | --- | --- |
| Header 强约束 | 魔数 `0x514649fb`；版本仅 2/3；`cluster_bits∈[9,21]`；`crypt_method∈{0,1,2}`；v3 `refcount_order≤6`（v2 固定 4）；v3 `header_length≥104`、8 对齐、≤ 首簇 | `BadMagic` `UnsupportedVersion` `HeaderTruncated` `InvalidClusterBits` `InvalidCryptMethod` `InvalidRefcountOrder` `InvalidHeaderLength` |
| 未知特性位 | `incompatible_features & ~known_mask(默认 0x1F，位 0–4)` 非零即拒绝；CORRUPT/DATA_FILE/EXT_L2 分别 fail-closed，DIRTY/COMPRESSION 提示 | `UnknownIncompatibleFeature` `ImageMarkedCorrupt` `ExternalDataFileFeature` `ExtendedL2Unsupported` `DirtyBitSet` `CompressionFeature` |
| Backing file | `backing_file_offset/size` 溢出与越界检查；识别绝对路径、Windows/UNC、`..`、内嵌 NUL、URI scheme（`nbd:`/`http:`/`file:` 等）；默认策略对任意非空 backing 报阻断 | `DangerousBackingFile` `BackingFileOutOfBounds` |
| Header Extensions | 从偏移 104 遍历 TLV（Type+Length+8 对齐数据，Type=0 结束）；长度/算术溢出、越过首簇或 `l1_table_offset`、缺失结束标记、未知类型、`0xE2792ACA` Backing Format | `HeaderExtensionLengthOverflow` `HeaderExtensionBoundaryViolation` `HeaderExtensionMissingEndMarker` `UnknownHeaderExtension` `BackingFormatExtension` |
| L1 表 | `l1_size` 覆盖 `ceil(virtual_size / (C·C/8))`；偏移簇对齐且不在簇 0；条目用掩码 `0x00fffffffffffe00` 取偏移、校验保留位与对齐；阻止重复 L2 与指向 Header/L1/Refcount 区间 | `L1SizeTooSmall` `L1OffsetUnaligned` `L1OffsetInHeaderCluster` `L1TableOutOfBounds` `L1EntryReservedBits` `L1EntryUnaligned` `L1TargetOverlapsMetadata` `DuplicateL2Table` `L2TableOutOfBounds` |
| L2 / 数据簇 | 标准条目（bit62=0）校验掩码偏移对齐、范围与元数据重叠；压缩条目（bit62=1）按 `x=62-(cluster_bits-8)` 拆解宿主偏移与额外 512B 扇区数，校验解码区间不越 EOF 及高位保留 | `L2EntryReservedBits` `L2ClusterUnaligned` `L2EntryInvalid` `DataClusterOutOfBounds` `DataClusterOverlapsMetadata` `CompressedClusterOutOfBounds` `CompressedDescriptorReservedBits` |
| Refcount 交叉审计 | 按 `refcount_table_offset/clusters` 与 `refcount_order`（1/2/4/8/16/32/64 位，含亚字节大端位打包）读取全部物理簇声明计数；扫描计算真实边计数（Header 簇 0 + L1 区 + L1→L2 边 + Refcount 表区 + 表→Block 边 + L2→数据簇边）逐簇比对；RT 条目越界/未对齐/块越界/自指/重叠 | `RefcountActiveButZero`（真实被引用却声明 0）、`RefcountSharedButOne`（多处共享却声明 1）、`RefcountMismatch`、`RefcountTable*`、`RefcountBlock*`、`RefcountSelfReference` |

所有 refcount 类 finding 都携带精确 `cluster_index` 与 `expected`（计算值）/
`actual`（声明值），例如共享簇报告 `cluster=5 expected=2 actual=1`。

## 合成对抗测试覆盖（`tests/qcow2_security_tests.cpp`，45 用例 / 198 断言）

测试在内存中用大端构造器合成布局一致的合法镜像（簇 0 Header、簇 1 L1、
簇 2 Refcount Table、簇 3 Refcount Block、簇 4 L2、簇 5/6 数据），并验证
合法 v2、v3、`refcount_order=6`（64 位）与 `=2`（4 位 nibble 打包）镜像
**零 finding 且 `accepted()`**——即审计模型与声明计数严格一致。

对抗镜像包括任务要求的全部样本：

- `/etc/passwd`、`/etc/shadow`、`../etc/shadow`、`nbd://`、`http(s)://`、
  `file:`、`ssh://` 与内嵌 NUL 的 backing_file；backing 描述符越界；
  宽松策略下良性相对路径放行而攻击仍阻断。
- L1[0] 指向簇 0（Header）/簇 1（L1）/簇 2（Refcount Table）；两个 L1
  条目别名同一 L2 表；L1 保留位与（64K 簇下）未对齐偏移。
- L2 数据簇落入 L1 元数据区；L2 保留位/未对齐宿主偏移；压缩描述符区间
  越界（`extra_sectors=15` 解码到 EOF 外）与 `cluster_bits=9` 高位保留位；
  界内压缩描述符正常解码。
- 活跃 L2 表簇声明 `refcount=0`；两个 L2 条目共享数据簇 5 而声明
  `refcount=1`；RT 指针指向 EOF 外、RT 槽位超出表、RT 自指、RT 块与 L1
  重叠、`refcount_table_clusters=0`。
- 非法 `cluster_bits`（0/8/22/31）、魔数/版本/截断头、非法
  `crypt_method`、`refcount_order=7`、三种非法 `header_length`、未知
  incompatible 位（bit50）、CORRUPT/DIRTY 特性位。
- 扩展长度 `0xFFFFFFFF` 溢出、TLV 越过 4096 簇边界、TLV 恰好填满首簇导致
  缺失结束标记、未知 TLV（Medium）、`Backing File Format` 扩展、
  未知扩展后正常 END 标记。
- `inspectFile` 往返与缺失文件 `IoError`/退出码 2。

## 格式依据与边界

位布局与 QEMU 官方 QCOW2 规范一致：魔数 `QFI\xfb`、v2 头 72 字节 / v3 固定
头 104 字节、L1/L2 偏移掩码 `0x00fffffffffffe00`、标准条目 flag
（copied bit63 / compressed bit62 / zero bit61）、压缩簇描述符
`x = 62 - (cluster_bits - 8)`、扩展魔数（END `0x0`、Backing Format
`0xE2792ACA` 等）、incompatible feature 位 0–4。

本库实现经典 64 位 L2 布局；遇到 `EXT_L2`（128 位扩展 L2）或外部数据文件
特性时按准入安全原则直接 High 阻断，而非误解析。API 当前为整镜像字节载入；
结构扫描复杂度关于文件大小近似线性（表项遍历有界），可直接嵌入服务进程，
后续如需流式/分块读取可在 `Qcow2Inspector` 下扩展而不改变报告模型。
