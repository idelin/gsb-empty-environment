# exfat_guard — 可嵌入的 exFAT 静态漏洞检测库（C++17，仅标准库）

终端外设准入网关在挂载外部存储 / 磁盘镜像前，需要对原始 exFAT 分区镜像做**无挂载**
静态检测，识别畸形卷结构（死循环、越界簇号、交叉链接、错误校验和、目录树环路、
位图矛盾等），避免内核 exFAT 驱动被恶意元数据触发死循环、缓冲区溢出或越界写入。

本仓库交付：

- `include/exfat_guard/exfat_guard.hpp` + `src/exfat_guard.cpp`：嵌入式检测库
  （静态库目标 `exfat_guard`），只依赖 C++17 标准库。
- `tests/test_exfat_guard.cpp` + `tests/exfat_micro_image.hpp`：自包含单元测试
  （自带合法微镜像构建器与全部恶意样本变异），无第三方测试框架。
- `tools/exfat_scan.cpp`：命令行扫描器；`tools/gen_samples.cpp`：样本镜像生成器；
  `tools/fuzz_scan.cpp`：确定性截断/变异健壮性扫雷。

## 构建与测试

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

环境为 macOS + Command Line Tools 时，`CMakeLists.txt` 会在调用方未指定工具链的
情况下自动优先使用 `/Library/Developer/CommandLineTools/usr/bin` 下的真实
`clang++/ar/ranlib`，规避 `/usr/bin` 下因 `xcode-select` 无活动开发者目录而失效的
shim。Linux / 其他平台使用默认工具链即可。

单独运行测试与 CLI：

```bash
./build/test_exfat_guard            # 27 个用例，全过返回 0
./build/exfat_scan <image.exfat>    # 有告警返回 1，干净返回 0，用法错误返回 2
./build/gen_exfat_samples samples   # 生成 1 个合法 + 21 个恶意样本
```

可选的 sanitizer 验证（仓库外手动执行）：

```bash
clang++ -std=c++17 -g -O1 -fsanitize=address,undefined -Iinclude -Itests \
  tests/test_exfat_guard.cpp src/exfat_guard.cpp -o /tmp/test_san && /tmp/test_san
```

## 库 API

两种只读输入方式，返回结构化 `ScanReport`（告警集合 + 解析出的 `Geometry`）：

```cpp
#include "exfat_guard/exfat_guard.hpp"

// 1) 内存字节视图（非拥有，调用期间有效）
std::vector<std::uint8_t> image = /* ... */;
exfat_guard::ScanReport report =
    exfat_guard::scan_image(exfat_guard::ByteView(image.data(), image.size()));

for (const exfat_guard::Alert& a : report.alerts) {
    // a.code / a.severity / a.code_name / a.message
    // a.offset（镜像字节偏移）/ a.cluster（簇号）/ a.path（目录路径）
}
if (report.clean()) { /* 零告警 */ }

// 2) 块读取接口（设备 / 流式镜像）
class MyReader : public exfat_guard::IBlockReader {
    std::uint64_t size() const override;
    bool read_at(std::uint64_t offset, void* buf, std::size_t n) override;
};
MyReader reader;
auto report2 = exfat_guard::scan_reader(reader);

// 3) 便捷文件扫描（标准库 fstream）
auto report3 = exfat_guard::scan_file("disk.exfat");
```

`ScanOptions` 可关闭各检测阶段并设置 `max_chain_clusters`、`max_directory_clusters`、
`max_directory_depth` 等安全上限。告警码为稳定枚举 `AlertCode`（名称字符串如
`FAT_CHAIN_LOOP`），严重度为 `Info/Warning/Error/Critical`。

## 检测覆盖与攻击不变量映射

| 攻击模型 | 检测项（AlertCode） |
| --- | --- |
| 位移参数越界 / 簇过大 | `BYTES_PER_SECTOR_SHIFT_INVALID`（shift 须 9–12）、`CLUSTER_SIZE_TOO_LARGE`（shift 和 >25，簇 >32 MiB）、`NUMBER_OF_FATS_INVALID` |
| 区间重叠 / 越界 | `FAT_OFFSET_INVALID`、`FAT_LENGTH_INVALID`、`FAT_REGION_OUT_OF_IMAGE`、`FAT_REGION_OVERLAPS_BOOT`、`FAT_HEAP_OVERLAP`（`FatOffset+FatLength` 与 `ClusterHeapOffset` 重叠）、`CLUSTER_HEAP_OFFSET_INVALID`、`CLUSTER_COUNT_INVALID`、`CLUSTER_HEAP_OUT_OF_IMAGE`、`ROOT_CLUSTER_INVALID` |
| 引导校验和 / 主备不一致 | `BOOT_SIGNATURE_INVALID`（`EXFAT   `）、`BOOT_MAGIC_INVALID`（`0x1FE=55 AA`）、`BOOT_REGION_TRUNCATED`、`BOOT_CHECKSUM_MISMATCH`、`BOOT_CHECKSUM_PATTERN_INVALID`、`BACKUP_BOOT_MISMATCH`（扇区 12 与扇区 0 逐字节比对）、`BACKUP_BOOT_CHECKSUM_MISMATCH`（扇区 23） |
| FAT 簇链攻击 | `FAT_CLUSTER_OUT_OF_RANGE`（簇号 `<2` 或 `>=ClusterCount+2`）、`FAT_CHAIN_LOOP`（链内环）、`FAT_BAD_MARKER`（`0xFFFFFFF7`）、`FAT_TABLE_TRUNCATED`、`CROSS_LINKED_CLUSTER`（跨文件/目录/位图/Up-Case 共享物理簇，全局簇→属主映射）、`NO_FAT_CHAIN_LENGTH_OVERFLOW`（NoFatChain 连续分配 `DataLength` 超出簇堆） |
| 目录项集畸形 | `DIRECTORY_ENTRY_SET_TRUNCATED`（声明集超出目录链）、`SECONDARY_COUNT_MISMATCH`（`SecondaryCount` 与实际 `0xC0/0xC1` 项数/类型不符，含 0）、`UNEXPECTED_SECONDARY_ENTRY`、`NAME_LENGTH_INVALID`（`NameLength>255` 或 0）、`FILE_NAME_CAPACITY_CONFLICT`（`NameLength > 15×Name 项数`）、`ENTRY_SET_CHECKSUM_MISMATCH`（16 位 EntrySetChecksum）、`DIRECTORY_TREE_CYCLE`（子目录 FirstCluster 反向指向祖先目录）、`DIRECTORY_READ_FAILED` / `DIRECTORY_LIMIT_REACHED` |
| 分配位图矛盾 | `ALLOCATION_BITMAP_MISSING`、`ALLOCATION_BITMAP_TOO_SMALL`（`DataLength < ceil(ClusterCount/8)`）、`ALLOCATION_BITMAP_OVERFLOW`（位图范围超出簇堆）、`ALLOCATION_BITMAP_CONFLICT`（被链引用的簇在位图中为空闲） |
| 输入不可读 / 过小 | `IMAGE_TOO_SMALL`、`IMAGE_READ_FAILED`、`SCAN_LIMIT_REACHED` |

## 规范实现要点

- 主引导扇区固定 512 字节：签名 `EXFAT   ` @0x03、`0x55AA` @0x1FE；字段偏移
  `FatOffset@0x50`、`FatLength@0x54`、`ClusterHeapOffset@0x58`、
  `ClusterCount@0x5C`、`FirstClusterOfRootDirectory@0x60`、`VolumeFlags@0x6A`、
  `BytesPerSectorShift@0x6C`、`SectorsPerClusterShift@0x6D`、`NumberOfFats@0x6E`、
  `PercentInUse@0x70`。
- 引导区布局：主引导区扇区 0–11（校验和扇区 11），备份引导区扇区 12–23
  （备份引导扇区 12、备份校验和扇区 23）。
- 引导校验和按 Microsoft exFAT 规范 Figure 1：对前 11×512 字节逐字节做
  32 位右循环累加（`C = ROR32(C,1) + byte`），跳过字节 106/107（VolumeFlags）
  与 112（PercentInUse）；校验和扇区以同一 UInt32 小端值重复填满 512 字节
  （128 个 DWORD）。库同时核对首字与整扇区重复模式，并独立校验备份引导区。
- 目录项集校验和按规范 Figure 2：对整个集合逐字节做 16 位右循环累加，跳过
  File 项偏移 2–3 的 `SetChecksum` 字段。
- 目录树从 `FirstClusterOfRootDirectory` 经 FAT 链拼接簇内容后线性解析；
  `0x85` File 集 = File + 1×`0xC0` Stream Extension + `SecondaryCount-1` 个
  `0xC1` File Name；`0x81` Allocation Bitmap / `0x82` Up-Case Table 按
  `FirstCluster@0x14` + `DataLength@0x18` 登记连续属主范围。

## 自包含测试镜像

`tests/exfat_micro_image.hpp` 以编程方式构造 24 KiB 合法微镜像（shift=9、
簇 512B、ClusterCount=16、FAT@24、堆@25），包含卷标、分配位图、Up-Case 项、
`/hello.txt`（簇 5）、`/subdir`（簇 6）与 `/subdir/inside.bin`（簇 7），
主备引导校验和与全部 EntrySetChecksum 均按规范独立计算——合法镜像**零告警**
（字节视图与 `IBlockReader` 两条路径均验证）。

恶意样本由同一构建器的变异方法生成，并在需要时重封非攻击目标的校验和，使每个
样本精准命中目标告警；测试断言具体 `AlertCode`、簇号与路径。覆盖：引导签名/魔数、
主/备校验和损坏、主备不一致、FAT/堆重叠、shift 越界、簇超 32 MiB、根簇非法、
簇链环路（8↔9）、跨文件交叉簇（inside 共享 hello 的簇 5）、非法簇号（1 与 200）、
NoFatChain 长度溢出、目录集截断（SecondaryCount=255）、SecondaryCount 不符
（=4 / =0）、NameLength 容量溢出（255 vs 15）、EntrySetChecksum 错误、子目录
环路（/subdir→根簇 4）、位图过短/溢出/与占用矛盾。

## 安全设计

- 所有镜像读取经 `ByteSource` 抽象并做偏移/长度边界检查；LE 整数解析不依赖
  未对齐访问；所有扇区/簇字节乘法与加法使用溢出安全检查。
- 位移仅在 9–12 且 shift 和 ≤25 时进入簇遍历；异常几何直接跳过深度分析，
  不存在巨量分配或移位未定义行为。
- 簇链遍历带单链 `seen` 集合（环检测）、步数上限与全局簇属主表（交叉链接）；
  目录递归带祖先集合（树环检测）、深度与总簇数上限。
- 已通过 `-fsanitize=address,undefined` 构建下的 27 个单测，以及 74,784 次
  截断/随机变异扫描（`tools/fuzz_scan`），无越界、UB 或崩溃。

## 文件清单

- `include/exfat_guard/exfat_guard.hpp` — 公共 API、枚举、`ByteView`、`IBlockReader`
- `src/exfat_guard.cpp` — 解析与检测引擎、校验和原语、`scan_image/scan_reader/scan_file`
- `tests/exfat_micro_image.hpp` — 合法微镜像构建器与恶意变异
- `tests/test_exfat_guard.cpp` — 27 个自包含单元测试
- `tools/exfat_scan.cpp` — 命令行扫描器
- `tools/gen_samples.cpp` — 样本镜像生成器
- `tools/fuzz_scan.cpp` — 确定性健壮性扫雷
- `CMakeLists.txt` — 库 / 工具 / 测试与 CTest 注册
