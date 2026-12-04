# cramfs_guard — CramFS 固件镜像静态安全校验库

面向边缘设备安全入库系统的 **Linux CramFS 只读固件镜像静态安全校验库**。
纯 C++17 标准库实现，**无任何第三方依赖**，可编译为静态库直接链入入库扫描
服务，也附带命令行扫描器与完整单元测试。

库只做静态结构校验，**不挂载、不解压、不执行镜像内任何代码**，因此可安全
扫描来源不可信的畸形固件。

## 需求与校验覆盖

| 需求点 | 实现位置与检查内容 | 主要问题码（级别） |
| --- | --- | --- |
| 超级块魔数 | 偏移 0 的 u32 必须为小端 `0x28CD3D45` | `BadMagic`（Error，终止遍历） |
| 签名校验 | 偏移 16 的 16 字节必须为 `Compressed ROMFS` | `BadSignature`（Error） |
| 镜像总长核验 | 超级块 `size` 与实际字节数双向比对；所有解析以实际长度为硬边界 | `DeclaredSizeMismatch`（声明过大=Error 截断；声明过小=Warning 尾部数据） |
| CRC 完整性 | 标准 CRC-32/IEEE 核验 `fsidcrc`；覆盖经典 52 字节超级块记录（40 字节头 + 内嵌 root inode），并兼容 40 字节头-only 覆盖 | `CrcMismatch`（Error） |
| 24/26 位偏移右移展开 | inode 第 3 个 u32 中 `namelen:6 / offset:26` 位域；存储值为 `byte_offset >> 2`（4 字节单位），解析时 `units << 2` 展开并做边界检查 | `OffsetOutOfBounds`、`InodeTruncated`、`NameTruncated`、`EmptyName` |
| 递归 inode 树 | 从偏移 40 的内嵌 root inode 开始深度优先遍历；深度上限默认 256 可配 | `RecursionDepthExceeded` |
| 目录子节点区间重叠 | 维护已访问 inode+名字区间索引，检测区间交叠/别名 | `ChildIntervalOverlap`（Error） |
| 父子/兄弟偏移环路 | 全局已访问 inode 记录偏移集合 + 深度双保险，任何偏移环（父回指、兄弟互指、记录复用）立即告警且不会递归失控 | `DirectoryCycle`（Error） |
| Block Pointer Table | 常规文件按 `ceil(size/4096)` 逐块检查：表数组越界、指针越界、尾偏移严格递增、块跨度为正 | `BlockTableOutOfBounds`、`BlockPointerOutOfRange`、`BlockPointerNotMonotonic`、`BlockSpanInvalid` |
| 数据块重叠 | 全局块区间索引检测跨文件/畸形指针导致的数据块重叠 | `DataBlockOverlap`（Error） |
| 高压缩膨胀比块 | 每块 `uncompressed / stored_span` 与阈值（默认 64×）比较，统计计数并逐条告警 | `HighCompressionRatio`（Warning，计入 `Stats.highRatioBlocks`） |
| 符号链接逃逸 | 按符号链接所在逻辑目录对目标做词法归一化；根之上的 `..` 溢出（如 `/evil/link -> ../../../../etc/passwd`）判定逃逸镜像根 | `SymlinkEscape`（Error）；目标越界 `SymlinkTargetTruncated` |
| 其他健壮性 | 未知文件类型、零大小却带偏移、空/内嵌 NUL 链接目标、文件读取失败 | `UnsupportedInodeType`、`ZeroSizeOffsetMismatch`、`SymlinkTargetInvalid`、`IoError` |

所有问题都带稳定的机器可读 `code`、级别、逻辑路径、镜像偏移和英文诊断
信息，可通过 `Report::toText()` / `Report::toJson()` 输出。

## 目录结构

```
include/cramfs_guard/cramfs_guard.hpp   公共 API（类型、Config、Report、validate*）
src/crc32.hpp / src/crc32.cpp           CRC-32/IEEE
src/le_reader.hpp                       带边界检查的小端读取与 inode 位域解码
src/validator.cpp                       超级块校验 + 递归遍历 + 全部安全检查
src/report.cpp                          问题码名称、文本/JSON 报告
tools/cramfs_guard_cli.cpp              命令行扫描器
tools/fixture_gen.cpp                   生成正常/畸形夹具（供 CTest 与手工验证）
examples/basic_usage.cpp                入库系统接入示例
tests/support/test_framework.hpp        零依赖迷你单元测试框架
tests/support/image_builder.hpp         真实位打包 CramFS 镜像构建器 + 变异工具
tests/test_superblock.cpp               魔数/签名/总长/CRC/文件 API
tests/test_traversal.cpp                偏移边界/截断/区间重叠/父子兄弟环/深度
tests/test_files.cpp                    BPT 递增/越界/跨度/重叠/膨胀比
tests/test_symlink.cpp                  符号链接根目录逃逸
tests/test_misc.cpp                     报告/配置/4000 例模糊冒烟
tests/test_main.cpp                     测试注册与运行入口
CMakeLists.txt                          库 + CLI + 示例 + 测试 + CTest
```

## 构建与测试

需要支持 C++17 的编译器（Apple Clang / GCC / Clang）与 CMake ≥ 3.16，
无需任何第三方依赖或网络。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

预期：`cramfs_unit_tests` 的 **41 个用例全部通过**；CTest 共 12 项
（单元测试、CLI 帮助、正常镜像文本/JSON，以及 8 个畸形夹具的 CLI 非零
退出检查）全部通过。构建后 `build/fixtures/` 下会生成 9 个镜像：
`valid.cramfs` 与 `bad_magic / crc_bad / parent_cycle / sibling_ring /
symlink_escape / offset_oob / bpt_oob / block_overlap`。

直接运行测试二进制：

```bash
./build/cramfs_tests
```

> macOS 沙箱环境备注：若 `/usr/bin/ar` 是未配置 developer directory 的
> xcode-select 失效垫片，CMake 会自动改用
> `/Library/Developer/CommandLineTools/usr/bin/ar` 与 `ranlib`；Linux 不受影响。

已额外使用 `-fsanitize=address,undefined` 构建并运行全部测试（含 4000 例
随机/变异缓冲区模糊冒烟），无任何 AddressSanitizer/UBSan 诊断。

## 命令行使用

```bash
./build/cramfs_guard_cli [选项] <cramfs-image>

选项：
  --json                 输出 JSON 报告
  --strict               将 Warning（如高膨胀比块）也视为入库失败
  --max-depth <n>        目录递归深度上限（默认 256）
  --ratio <x>            高膨胀比阈值（默认 64.0）
  --no-crc               跳过 CRC 核验
  -h, --help             帮助

退出码：0 = 无 Error（默认 Warning 不阻断）；1 = 发现阻断问题；
        2 = 命令行参数错误；3 = 镜像文件无法读取。
```

示例：

```bash
./build/cramfs_guard_cli build/fixtures/valid.cramfs
./build/cramfs_guard_cli --json build/fixtures/symlink_escape.cramfs
./build/cramfs_guard_cli --strict build/fixtures/valid.cramfs
```

正常镜像输出 `result: PASS (no errors)`；畸形镜像会逐条列出
`[ERROR] Code path=... offset=0x...` 并以退出码 1 结束，可直接被入库
流水线的 shell/CI 判定使用。

## 库接入

公共头文件只有一个：`include/cramfs_guard/cramfs_guard.hpp`，链接
`cramfs_guard` 静态库即可。

```cpp
#include "cramfs_guard/cramfs_guard.hpp"

int admit(const std::string& image_path) {
    cramfs_guard::Config config;          // 可调深度、膨胀比阈值、CRC、strict
    const cramfs_guard::Report report =
        cramfs_guard::validateFile(image_path, config);

    if (!report.acceptable(config.treatWarningsAsErrors)) {
        for (const cramfs_guard::Issue& issue : report.issues) {
            // issue.code / severity / path / offset / message
        }
        return 1;                          // 拒绝入库
    }
    return 0;                              // 放行
}

// 也可直接校验已读入内存的镜像：
// cramfs_guard::Report r = cramfs_guard::validateImage(ptr, size, config);
// cramfs_guard::Report r = cramfs_guard::validateImage(image_vector, config);
```

CMake 接入（本仓库作为子目录或安装后）：

```cmake
add_subdirectory(path/to/cramfs-guard)
target_link_libraries(ingest_service PRIVATE cramfs_guard)
```

或手工编译：

```bash
clang++ -std=c++17 -Iinclude your_app.cpp build/libcramfs_guard.a -o your_app
```

`examples/basic_usage.cpp` 是一个可编译的最小接入示例（CMake target
`cramfs_guard_example`）。

## 测试设计

`tests/support/image_builder.hpp` 实现了一个与内核格式一致的 CramFS
序列化器：按位打包 12 字节 inode（`mode|uid`、`size:24|gid:8`、
`namelen:6|offset:26`）、生成 `namelen<<2` 的 4 字节对齐名字记录、
`offset<<2` 偏移展开、尾偏移 block pointer table，并使用**独立的
CRC-32 实现**封超级块，作为库 CRC 代码的独立预言机。测试在此基础上通过
字段改写、截断、重定向偏移、手工构造重叠布局等方式精确触发每一类告警：

- 正常富树镜像（6 目录 / 4 常规文件 / 4 符号链接 / 1 字符设备）放行并核对统计；
- 魔数/签名/CRC/总长各类破坏；空与超短缓冲；文件 API 往返与缺失文件；
- 26/24 位偏移展开边界、偏移越界、超级块区内偏移、记录/名字截断、空名；
- 移位目录流造成的子节点区间重叠、root 流回指的父环、`ringA↔ringB`
  交叉补丁的兄弟环、超深链；
- BPT 表越界、指针越界、非递增、负跨度、跨文件数据块重叠、1024×
  高膨胀块计数与阈值/strict 行为；
- 相对 `..` 爬升与绝对目标 `..` 逃逸、镜像内绝对/相对安全链接、目标越界、
  空链接；
- 4000 例随机/变异缓冲模糊冒烟，确保任何畸形输入都不崩溃、不越界。

## 安全与局限

- 所有多字节读取都经过 `ByteReader` 的显式区间检查，使用手工小端解码，
  无未对齐访问、无依赖主机字节序、无越界指针运算。
- 遍历有递归深度上限；目录大小、inode `size`（24 位）与偏移字段宽度
  本身限定了结构规模；环路通过访问集合与深度双重终止，杜绝递归 DoS。
- 本库是**静态结构校验器**：不实现 CramFS 的 zlib/deflate 解压，膨胀比
  依据 block pointer 尾偏移差值与未压缩块大小估算，用于发现“极小存储跨度
  声称极大未压缩尺寸”的解压炸弹风险；不验证压缩流本身的合法性。
- CRC 采用 CramFS 经典 `fsidcrc` 方案（覆盖含 root inode 的 52 字节超级块
  记录，校验时将 crc 字段清零），并对 40 字节头-only 镜像做兼容核验。

## 任务原始需求

> 边缘设备安全入库系统在扫描只读 Linux CramFS 固件镜像时，需防范畸形目录
> 偏移形成递归环路、块指针表越界或数据块重叠触发的解析越界与拒绝服务。
> 请用 C++17 标准库开发可直接接入入库系统的 CramFS 静态安全校验库，不引入
> 第三方依赖。实现须涵盖超级块魔数、镜像总长与 CRC 完整性核验，递归遍历
> inode 树并校验 24 位偏移右移展开后的边界合法性、目录子节点区间重叠及
> 父子/兄弟偏移环路；对常规文件逐块检查 block pointer table 递增性与越界
> 指针，统计高压缩膨胀比块并拦截符号链接目标逃逸镜像根目录。请提供完整
> 单元测试以验证正常镜像放行及各类越界、环路告警。
