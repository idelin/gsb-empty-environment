# udif_guard — UDIF/DMG 静态结构准入检测组件

`udif_guard` 是一个**纯 C++17 标准库**实现的静态漏洞检测组件，供终端软件准入
网关与镜像安全扫描宿主以静态库形式直接链接。它在挂载或解压 Apple UDIF
（DMG）镜像之前，解析镜像结构并识别针对 UDIF 解析器的结构性攻击。组件**不挂载、
不解压、不依赖任何第三方库**，所有整数按大端序解析，所有区间运算均做 uint64
溢出检查。

任务契约覆盖：

- 从镜像末尾定位并解析 512 字节大端 `koly` 尾块（魔数 `0x6B6F6C79`、版本 4、
  `DataForkOffset/Length`、`XmlOffset/Length`、全局 `SectorCount` 与校验字段）；
- 校验 DataFork / XML 区间无加法回绕、不越过尾块起点、互不重叠；
- 从 XML plist 的 `blkx` `<data>` 中提取 Base64 内嵌的二进制 `mish` 块表
  （魔数 `0x6D697368`、`FirstSectorNumber`、`SectorCount`、`DataStart`、
  `NumberOfBlockChunks` 与 40 字节条目；覆盖 Zero/Raw/zlib/bzip2/LZFSE 与
  `0xFFFFFFFF` 结束标记）；
- 静态审计全部逻辑扇区与物理偏移：逻辑区间重叠或超出 `koly.SectorCount`、
  物理 `CompressedOffset+CompressedLength` 越出 DataFork 或跨块别名复用、
  缺少/提前截断结束标记的走私构造、单块与总解压膨胀比超预算的解压炸弹；
- 随库交付头文件、源码、CLI 与覆盖 3 个合法镜像和 25 类恶意样本的单元测试。

格式字段偏移、判定规则与全部稳定代码见 [`docs/FORMAT_AND_AUDIT.md`](docs/FORMAT_AND_AUDIT.md)。

## 目录结构

```
include/udif_guard.hpp              # 便捷伞头（#include <udif_guard.hpp>）
include/udif_guard/udif_guard.hpp   # 公共 API：类型、选项、报告、审计入口
src/codec.hpp                       # 内部：大端读写、溢出检查、Base64、XML 扫描
src/koly.cpp                        # koly 512 字节尾块解析
src/mish.cpp                        # XML/blkx 提取、mish 头与 40B 条目解析
src/audit.cpp                       # 检测引擎：扇区/物理/结束标记/膨胀预算
src/report.cpp                      # Finding 代码名、文本与 JSON 报告
src/io.cpp                          # audit_file 读盘入口
tools/dmg_audit.cpp                 # 命令行审计工具
tools/gen_fixtures.cpp              # 生成确定性夹具语料 + manifest.tsv
tests/fixture_builder.hpp           # 内存镜像/ mish / plist / koly 构造器
tests/samples.hpp                   # 28 个合法/恶意样本工厂与目录
tests/test_framework.hpp            # 零依赖迷你测试框架
tests/test_koly.cpp                 # koly 解析与区间校验
tests/test_mish.cpp                 # mish 解析、结束标记、Base64/XML
tests/test_audit.cpp                # 引擎规则矩阵、预算策略、报告渲染
tests/test_fixture_files.cpp        # 磁盘夹具 + audit_file 端到端断言
tests/test_fuzz.cpp                 # 确定性随机/变异模糊与极端长度健壮性
CMakeLists.txt                      # 静态库 + 测试 + 工具 + CTest（主构建）
Makefile                            # 无 CMake 时的等价构建入口
```

## 构建与测试

需要 C++17 编译器（Apple clang / clang / g++ 均可）与 CMake ≥ 3.16。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以使用 Makefile（自动生成夹具并运行全部测试）：

```sh
make test
```

测试二进制直接运行：`./build/dmg_guard_tests`（37 个用例，含 7000+ 次确定性
模糊迭代）。夹具由 `generate_fixtures` 目标在构建时生成到
`build/generated_fixtures/`（含 28 个 `.dmg` 与 `manifest.tsv`）。

本仓库在自带工具链的沙箱中验证过 Apple clang 21 + CMake 4.2；`CMakeLists.txt`
会在 `project()` 前自动选用可用的 `ar`（兼容 `/usr/bin/ar` 为 xcode-select
垫片、真实归档器位于 Command Line Tools 前缀的环境）。

## 命令行用法

```sh
# 审计单个镜像；SAFE 退出码 0，发现 Error 退出码 1，用法错误退出码 2
./build/dmg_audit path/to/image.dmg

# JSON 报告（供网关日志/策略引擎消费）
./build/dmg_audit --json image.dmg

# 调整膨胀预算与全局扇区上界
./build/dmg_audit --block-ratio 200 --total-ratio 50 \
                  --max-expanded 1073741824 --sector-count 1048576 image.dmg
```

对生成的样本语料可直接体验：

```sh
./build/dmg_audit build/generated_fixtures/valid_basic.dmg
./build/dmg_audit build/generated_fixtures/mal_sector_overlap.dmg   # 退出码 1
./build/dmg_audit build/generated_fixtures/mal_block_bomb.dmg --json
```

## 库集成示例

链接静态库目标 `dmg_guard`（CMake 中 `target_link_libraries(my_gateway PRIVATE dmg_guard)`，
头文件目录为 `include/`）：

```cpp
#include <udif_guard.hpp>

int inspect(const std::vector<std::uint8_t>& image) {
    udif_guard::AuditOptions options;
    options.max_block_expansion_ratio = 200.0;   // 单块膨胀预算
    options.max_total_expansion_ratio = 50.0;    // 总膨胀预算
    options.sector_count_override = 0;           // 0 = 读 koly 保留槽/派生

    udif_guard::AuditReport report = udif_guard::audit_image(image, options);
    if (!report.safe) {
        for (const udif_guard::Finding& f : report.findings) {
            // f.code 为稳定枚举；udif_guard::finding_code_name(f.code)
            // 给出 snake_case 机器码，f.message 含偏移与区间细节。
            reject_or_quarantine(f);
        }
        return 1;
    }
    return 0;  // 结构审计通过，可进入后续挂载/解压流程
}
```

读盘场景可用 `udif_guard::audit_file(path, options)`；需要流式/内存映射的宿主
可自行取得字节后调用 `audit_image(const uint8_t*, size_t, options)`。

报告提供 `has(FindingCode)`、`find()`、`find_all()`、`error_count()` 等查询，
以及 `report_to_text()` / `report_to_json()` 两种渲染。所有解析函数对畸形输入
不抛异常（仅按值/向量返回），模糊测试覆盖随机字节、截断、插入删除与极端长度
字段，并在 ASan+UBSan 下验证无内存错误。

## 判定语义

- `FindingCode` 是稳定机器码，名称字符串（如 `sector_interval_overlap`、
  `physical_alias_reuse`、`mish_early_end_marker`、
  `block_expansion_ratio_exceeded`）可直接用于告警与指标。
- `Severity::Error` 计入 `safe == false`；`Severity::Warning`（如
  `mish_bad_version`、`mish_trailing_bytes`、`zero_chunk_with_physical_length`、
  非严格模式的 `unknown_chunk_type`）保留可见但不否决。
- 预算默认值偏宽松（比率 1024）以避免误伤真实镜像；准入网关应按自身策略收紧。

## 测试覆盖

- 合法样本：五种压缩类型同表平铺、多 blkx 表相邻分区（含 `plst` 数据块）、
  大 Zero 游程；在收紧预算（单块 100 / 总量 50）下仍判 SAFE。
- 恶意样本一一对应任务攻击面：尾块魔数/版本/头大小、区间回绕/越界/重叠、
  Base64 损坏、无 mish、mish 魔数/头截断/表截断、缺 END、提前 END、尾部多余
  字节、未知类型、逻辑扇区重叠/超 koly 上界/溢出、物理越界/溢出/别名复用、
  空数据块、单块炸弹、总量炸弹、绝对字节上限、超短镜像、缺失文件。
- 每个样本同时断言 `safe` 判定与必需的稳定代码；`ctest` 另含 CLI 合法/恶意/
  JSON 端到端用例（恶意用例以 `WILL_FAIL` 断言非零退出码）。
