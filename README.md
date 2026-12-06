# rpmscan — 可嵌入的 RPM v4 静态漏洞检测库

面向软件供应链准入网关与制品镜像扫描器的纯 C++17 库：在接纳不可信 RPM v4
二进制包时，按多层二进制规范完成结构解析，并精准识别不可变头区域走私、
索引越界/重叠、整型未对齐、字符串终止缺陷、文件表错配与路径穿越、摘要
篡改、尺寸记账不符等攻击样本；对合规包体零误报放行。

- 纯 C++17 标准库实现，**零第三方依赖**；内置 FIPS 180-4 SHA-256。
- macOS（Apple Clang 21）下以 `-std=c++17 -Wall -Wextra -Wpedantic -Werror`
  编译全部目标零警告；ASan + UBSan 下 641 项检查与 37 个样本清扫无报告。
- 附带自包含单元测试（无测试框架）与 37 个二进制夹具（合法样本 + 全攻击类）。

## 目录结构

```
include/rpmscan/rpmscan.hpp   公开 API：ScanResult/Finding/Code/scanRpm/...
src/sha256.cpp               内置 SHA-256（含流式接口与十六进制输出）
src/rpm_scanner.cpp           Lead/Header 解析、全部校验与跨表耦合检测、JSON、文件读取
tests/rpm_builder.hpp         内存 RPM 样本工厂 + 37 项夹具目录（测试与生成器共用）
tests/test_rpmscan.cpp        自包含单元测试（641 项 CHECK）
tests/run_cli_checks.sh       基于 manifest 的 CLI 黑盒检查
tests/fixtures/               生成的 *.rpm 样本与 manifest.tsv（随仓库提供）
tools/rpmscan_cli.cpp         命令行扫描器（人类可读 / --json）
tools/gen_fixtures.cpp        夹具与 manifest 生成器
CMakeLists.txt                CMake 构建（库 + CLI + 测试 + 夹具生成 + ctest）
Makefile                      免 CMake 的便捷构建（make test）
docs/format.md               线格式与检测规则对照说明
```

## 构建与测试

### CMake（推荐）

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

`ctest` 包含两个测试：`unit_tests`（C++ 全量断言）与 `cli_fixtures`
（重新生成夹具并驱动 CLI 校验 37 个样本的退出码与稳定错误码）。

macOS 精简环境下若 `/usr/bin/ar`、`/usr/bin/ranlib` 是失效的 xcode-select
桩，CMake 会自动优先选用 `/Library/Developer/CommandLineTools/usr/bin` 下的
真实归档器；也可显式传入 `-DCMAKE_AR=... -DCMAKE_RANLIB=...`。

### Makefile

```sh
make            # 构建静态库、CLI、单元测试、夹具生成器到 build-make/
make test       # 运行单元测试 + CLI 夹具检查
make fixtures   # 重新生成 tests/fixtures
make clean
```

直接严格编译（与 CI 同等警告等级）：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Werror -Iinclude \
  tests/test_rpmscan.cpp src/sha256.cpp src/rpm_scanner.cpp \
  -o rpmscan_tests && ./rpmscan_tests
```

## CLI 用法

```sh
build/rpmscan_cli [--json] [--help] <file.rpm> [more.rpm ...]
```

- 退出码 `0`：全部样本 `accepted`（无 Error/Critical 发现）；`1`：存在恶意/
  畸形样本；`2`：用法错误。
- `--json` 每行输出 `{"file":..., "scan":{...}}`，其中 `findings[].code`
  为稳定错误码名（如 `RegionRilMismatch`、`PathTraversal`、`Sha256Mismatch`）。

示例：

```sh
$ build/rpmscan_cli tests/fixtures/benign.rpm
ACCEPT  tests/fixtures/benign.rpm  (sha256=ok, files=1, payload=64 bytes)

$ build/rpmscan_cli --json tests/fixtures/region_smuggle.rpm
{"file":"...","scan":{"accepted":false,...,"findings":[{"code":"RegionRilMismatch",...}]}}
```

## 嵌入 API

```cpp
#include <rpmscan/rpmscan.hpp>

std::vector<std::uint8_t> image = /* 读入的 RPM 字节 */;
rpmscan::ScanResult result = rpmscan::scanRpm(image);

if (!result.accepted) {
    for (const rpmscan::Finding& f : result.findings) {
        // f.code / f.severity / f.section / f.tag / f.message / f.fileOffset
        std::fprintf(stderr, "[%s] %s: %s\n",
                     rpmscan::severityName(f.severity),
                     rpmscan::codeName(f.code), f.message.c_str());
    }
    // 例如 result.has(rpmscan::Code::PathTraversal)
} else {
    // result.sha256Verified、result.files、result.payloadSize ...
}

// 也可直接扫描文件或复用内置哈希：
auto byFile = rpmscan::scanRpmFile("/path/to/package.rpm");
std::string hex = rpmscan::sha256Hex(image.data(), image.size());
std::string json = rpmscan::toJson(result);
```

库对畸形输入永不越界读取、不因结构错误抛出异常（仅 `std::bad_alloc` 等
宿主级资源异常可能传播）；所有诊断均为 `Finding`。`Code` 枚举值与
`codeName()` 字符串是稳定契约，新增码只追加、不重排。

## 检测覆盖与错误码

| 层面 | 校验 | 主要错误码 |
| --- | --- | --- |
| Lead (96B, BE) | 魔数 `ED AB EE DB`、major=3/minor=0、type∈{0,1}、signature_type=5、name[66] 含 NUL | `FileTooShort` `LeadMagic` `LeadVersion` `LeadType` `LeadSignatureType` `LeadNameNul` |
| Header 框架 | 16B Intro 魔数 `8E AD E8 01`、保留字为 0、nindex/hsize 与整段跨度不越界 | `HeaderMagic` `HeaderReserved` `HeaderTruncated` `HeaderSpanOverflow` |
| 索引/数据区 | 类型 1..9；INT16/32/64 偏移 2/4/8 对齐；`count*elem` 溢出与区间 `[0,hsize)`；任意两条有效区间重叠；STRING/STRING_ARRAY/I18NSTRING 逐串 NUL 终止且条数等于 count；重复 tag | `UnknownTagType` `NegativeDataOffset` `DataRangeOutOfBounds` `CountOverflow` `MisalignedInteger` `DataRangeOverlap` `StringUnterminated` `StringCountMismatch` `DuplicateTag` |
| 不可变区域 | Signature `62` / Main `63` 外层项为 BIN/count=16，指向数据区内 16B 尾标；尾标记录 tag 相符、type=BIN、count=16、有符号 offset=`-ril*16` 且 `1<=ril<=nindex`、`ril==nindex`；尾标越界/正偏移/ril 不符/重复 tag 全部拦截 | `RegionTagMissing` `RegionTrailerOutOfBounds` `RegionTrailerBadTag` `RegionTrailerBadType` `RegionTrailerBadLength` `RegionTrailerBadOffset` `RegionRilOutOfRange` `RegionRilMismatch` `DuplicateTag` |
| 摘要 | Signature `RPMSIGTAG_SHA256(273)` 为 64 位十六进制；与 Main Header 原始字节流（Intro+索引+数据）SHA-256 逐字节比对 | `Sha256Missing` `Sha256Malformed` `Sha256Mismatch` |
| 文件表耦合 | `DIRINDEXES(1116)`/`BASENAMES(1117)`/`DIRNAMES(1118)`/`FILESIZES(1028)` 或 `LONGFILESIZES(5008)` 计数严格相等；`FILEMODES(1030)` 计数一致；`DIRINDEXES[i] < len(DIRNAMES)`；拼接路径拦截 `..`、空文件名、重复路径、非绝对路径 | `FileTableCountMismatch` `FileModeCountMismatch` `DirIndexOutOfRange` `PathTraversal` `EmptyBasename` `DuplicatePath` `PathNotAbsolute` |
| 尺寸记账 | `RPMSIGTAG_SIZE(1000)`/`RPMSIGTAG_PAYLOADSIZE(1019)` 与 Main Header 之后文件剩余字节数一致；文件大小累加 64 位溢出 | `SignatureSizeMismatch` `PayloadSizeMismatch` `FileSizeOverflow` |
| I/O | 文件无法打开/读取 | `FileReadError` |

`ScanResult.accepted` 仅在不存在任何 `Error`/`Critical` 发现时为真；
CLI 据此决定退出码，网关可直接以 `result.accepted` 作为准入判定。

## 攻击样本与测试

`tests/fixtures/manifest.tsv` 列出 37 个样本及其期望主错误码，覆盖任务要求的
全部场景：合法最小包零发现；负偏移不可变区域走私（`region_smuggle`，
尾标 `ril=9` 而 `nindex=10`）、正偏移/坏类型/坏长度/尾标越界/重复区域 tag；
索引区间重叠；INT16/32/64 未对齐；字符串未终止；`DIRINDEXES` 越界与各组
计数错配；`..` 穿越、空基名、相对路径、重复路径；SIZE/PAYLOADSIZE 不符与
累加溢出；SHA-256 标签篡改、Main Header 字节篡改、摘要格式错误/缺失；以及
Lead/Header 各类框架损坏与截断。

单元测试还包含：SHA-256 标准向量与 55/56/64/65/100/1000 字节边界向量
（与 Node `crypto` 参考实现一致）、空/全零/随机输入与 256 次变异的不崩溃
性测试、对 Main Header 每个字节翻转必被拒的约 400 项断言，以及 `scanRpmFile`
路径扫描。

## 实现说明

- 所有多字节整数按大端读取；索引项 `offset` 按**有符号 32 位**解释，区域
  尾标的负偏移采用上游 RPM 不可变区域语义：外层 62/63 索引项以普通数据
  偏移指向数据区内 16 字节尾标，尾标本身是一条索引记录，其 `offset` 编码
  区域覆盖的索引字节数 `-ril*16`。
- 所有区间/计数运算使用 64 位与 `__builtin_*_overflow` 检查；跨表遍历以
  数据区实际可读元素数为上界，不信任被篡改的 `count`，从根上避免越界与
  超长循环。
- 重叠检测为起点排序 + 最大右端扫描，O(n log n)；字符串遍历严格限定在
  `hsize` 内并逐串查找 NUL。

详见 `docs/format.md`。
