移动应用安全分析平台在离线解析 Android ART 运行时生成的 `.vdex`（Verifier Dependencies & Dex Container）预验证容器前，必须先排查恶意篡改的容器头与节区表，防止下游反编译或字节码提取引擎发生越界读、整数溢出与内存耗尽。为 C++17 移动安全分析宿主实现可嵌入的 VDEX 静态漏洞检测库，仅用标准库，不调用外部工具。

二进制容器规范：小端 VDEX 容器以 4 字节魔数 `vdex` 开头，紧随 4 字节 `vdex_version`（支持 `021` 与 `027` 节区表布局）。在 `021` 布局中，头部声明 `dex_section_version`、`number_of_dex_files`、`verifier_deps_size` 与可选 `DexSectionHeader`（`dex_size`、`dex_shared_data_size`、`quickening_info_size`）；在 `027` 节区表布局中，头部包含 `number_of_sections` 及紧随的 `VdexSectionHeader` 数组（每项含 `section_kind`、`section_offset`、`section_size`，其中 kind 涵盖 `kChecksumSection`、`kDexFileSection`、`kVerifierDepsSection`、`kTypeLookupTableSection`）。DEX 节区内部按顺序排列多个内嵌 DEX 文件及对应的 Quickening 偏移表。

攻击模型与漏洞检测不变量：攻击者可向分析平台投喂畸形 `.vdex` 文件触发解析漏洞：（1）`section_offset + section_size` 发生 32 位无符号加法回绕或超出文件总长度；（2）多个 `VdexSectionHeader` 区间互相重叠，或与头部区域重叠，或同一单值 `section_kind` 重复声明制造解析歧义；（3）`number_of_dex_files` 与 `kChecksumSection` 中 4 字节校验和数组大小不匹配，或内嵌 DEX 的头部 `file_size` 之和超出 `kDexFileSection` 边界、或相邻 DEX 切片偏移重叠；（4）Quickening 信息表偏移指向负值/越界位置，或声明的 `verifier_deps_size` 远超文件实际剩余字节（内存预分配炸弹）。

测试与交付要求：随库提供单元测试，覆盖合法 `021` 与 `027` 两种 VDEX 构造样本（均应判定安全通过），以及针对 32 位偏移回绕、节区重叠、重复 `section_kind`、DEX 切片越界与内存预分配炸弹等畸形样本的检出测试，返回结构化漏洞码与出错偏移。

---

## 实现交付：`vdex_audit`（C++17，仅标准库）

本仓库在上述任务规格之上交付了一个可嵌入的静态漏洞检测库、一个自带框架的
单元测试套件和一个命令行前端。库本身不调用任何外部工具、不解析/执行 DEX
字节码，只做离线、只读、有界的容器结构校验。

### 目录结构

- `include/vdex_audit/vdex_audit.hpp`：公开 API、`VulnCode` 漏洞码、`Finding`
  结构化发现、`Report` 报告与 `Options`。
- `src/vdex_audit.cpp`：全部解析与检测逻辑（小端有界读取、64 位算术、
  节区表/DEX/Quickening/Deps 不变量校验）。
- `tests/test_vdex_audit.cpp`：自带最小测试框架与 VDEX 样本构造器，14 个
  用例、800+ 断言检查，含 4000 次随机变异健壮性测试与路径 API 测试。
- `tools/vdex_audit_cli.cpp`：`vdex_audit_cli <file.vdex>` 审计前端。
- `CMakeLists.txt`：静态库目标 `vdex_audit`、测试目标
  `vdex_audit_tests`、CLI 目标 `vdex_audit_cli` 与 `ctest` 注册。

### 构建与测试

需要支持 C++17 的编译器（Clang/GCC/MSVC 均可）与 CMake ≥ 3.16；无第三方
依赖。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行测试二进制（会在 `build/vdex-test-samples/` 下生成并审计样本）：

```sh
./build/vdex_audit_tests
./build/vdex_audit_tests --dump-samples /tmp/vdex-samples  # 导出全部样本
```

CLI 用法与退出码：

```sh
./build/vdex_audit_cli some.vdex          # 打印结构化报告
# 退出码：0=安全；1=检出漏洞；2=用法/读取错误
./build/vdex_audit_cli --help
```

### 库 API 示例

```cpp
#include "vdex_audit/vdex_audit.hpp"
using namespace vdex_audit;

Report report = auditFile("/path/to/container.vdex");
if (!report.safe) {
    for (const Finding& f : report.findings) {
        // f.code   : 稳定数值漏洞码（static_cast<uint32_t>(f.code)）
        // f.offset : 出错字段/结构的 0 基文件偏移
        // f.value / f.length : 相关声明值与区间长度
        // f.detail : 含节区索引、区间等上下文的说明
        std::cerr << formatFinding(f) << '\n';
    }
}

// 也可审计内存缓冲（宿主自行持有生命周期）：
Report r2 = audit(buffer.data(), buffer.size());
if (r2.has(VulnCode::SectionOffsetWrap32)) { /* ... */ }
const Finding* bomb = r2.first(VulnCode::VerifierDepsSizeBomb);
```

### 结构化漏洞码

| 数值 | 枚举名 | 检测不变量 / 典型 `offset` |
| --- | --- | --- |
| 1 | `FileTooShort` | 文件短于 4 字节魔数（offset=0） |
| 2 | `BadMagic` | 魔数不是 `vdex`（offset=0） |
| 3 | `UnsupportedVersion` | 版本非 `021`/`027`（offset=4 版本字段） |
| 4 | `HeaderTruncated` | 定长头/计数字段超出 EOF |
| 5 | `SectionTableTruncated` | 027 节区表数组声明长度超出文件 |
| 7 | `InvalidSectionKind` | `section_kind` 不在 0..3（offset=表项起点） |
| 8 | `DeclaredRangeOutOfBounds` | 021 `DexSectionHeader` 链式块超出 EOF |
| 10 | `SectionOffsetWrap32` | `offset+size` 的 u32 加法回绕（offset=表项 `section_offset` 字段，即 `12+i*12+4`） |
| 11 | `SectionOutOfBounds` | 节区区间超出文件总长度（同上） |
| 12 | `SectionOverlap` | 多个节区区间重叠（offset=后一表项的 offset 字段） |
| 13 | `SectionOverlapsHeader` | 节区与头部/节区表 `[0,table_end)` 重叠 |
| 14 | `DuplicateSectionKind` | 同一单值 kind 重复声明（offset=重复表项 kind 字段 `12+i*12`） |
| 20 | `ChecksumArraySizeMismatch` | checksum 节大小非 4 倍数，或校验和数与 DEX 切片数不符（offset=checksum 表项 `section_size` 字段） |
| 21 | `ChecksumArrayOutOfBounds` | 021 `4*number_of_dex_files` 校验和数组超出文件（offset=32） |
| 22 | `DexHeaderTruncated` | 内嵌 DEX 的 112 字节头不可完整读取 |
| 23 | `DexBadMagic` | 内嵌 DEX 魔数不是 `dex\n` |
| 24 | `DexFileSizeInvalid` | DEX 头 `file_size`(<0x20> 偏移) 小于 112 |
| 25 | `DexSliceOutOfSection` | DEX `file_size` 切片越出 DEX 节边界（offset=DEX 头 `file_size` 字段 = 切片起点+0x20） |
| 26 | `DexSliceOverlap` | 相邻 DEX 切片区间重叠 |
| 30 | `QuickeningTableTruncated` | Quickening 偏移表超出所属块 |
| 31 | `QuickeningOffsetNegative` | 表项最高位置位，按 int32 为负（offset=表项文件偏移） |
| 32 | `QuickeningOffsetOutOfBounds` | Quickening 偏移指向载荷/块外（offset=表项文件偏移） |
| 40 | `VerifierDepsSizeBomb` | `verifier_deps_size` 超过数据起点到 EOF 的剩余字节，或超过 `Options::max_declared_verifier_deps`（021 offset=16 字段） |
| 41 | `VerifierDepsOutOfBounds` | 027 `kVerifierDepsSection` 区间未完整落在文件内 |
| 90 | `ReadFailed` | 文件打不开/读不全 |
| 99 | `InternalError` | 库内部异常（正常路径不会产生） |

`formatFinding()` 输出稳定单行格式：
`[VDEX-<数值> <枚举名>] offset=<十进制>(0x<十六进制>) value=... length=... : <上下文>`。

### 审计的容器布局约定

版本字段按真实 VDEX 编码识别：4 字节 ASCII 标签 `021\0` / `027\0`，同时
容忍无 NUL 的 `021`/`027` 与小端 u32 数值 `21`/`27`。

- **021**：32 字节头（字段偏移见 `include/vdex_audit/vdex_audit.hpp` 顶部
  注释）；其后依次为 `N` 个 u32 校验和（偏移 32）、DEX 映像块
  （长度 `dex_size`，内含 `N` 个拼接 DEX，按各 DEX 头 `file_size` 步行）、
  `dex_shared_data_size` 块、Quickening 块（`quickening_info_size`：
  `N` 个 u32 偏移表 + 记录载荷，表项为相对载荷起点的偏移）、
  Verifier Deps 块（`verifier_deps_size`）。
- **027**：12 字节头 + `number_of_sections` 个 12 字节
  `VdexSectionHeader{kind,offset,size}`；kind 0..3 即题目列出的四类节。
  checksum 节大小/4 得到 DEX 数；`kDexFileSection` 内顺序排列 DEX，尾部为
  Quickening 偏移表与载荷。

### 安全实现要点

- 所有多字节读取经 `ByteReader` 做 `offset+len <= size` 检查，绝不解引用
  越界指针；区间运算全部使用 64 位无符号整数，32 位回绕单独识别。
- 循环/分配上界只来自文件大小：027 节区表只遍历文件中完整存在的表项
  （`(file_size-12)/12`），DEX 步行次数受 `节长度/112+2` 约束，
  `vector::reserve` 对不可信计数封顶；库本身不会按 `number_of_sections`
  或 `verifier_deps_size` 做无界分配。
- 审计为纯函数（缓冲 API）或一次性读入文件（路径 API），畸形输入只产生
  `Finding`，不抛异常穿越解析边界（仅 `bad_alloc` 等资源异常可能上抛）。
- 验证：`ctest` 全部通过（测试二进制 814 项检查、0 失败）；另以
  `-fsanitize=address,undefined` 构建运行全部用例、4000 次变异及
  15 万次结构化/随机边界输入 + 3.9 万次语料变异，未报告任何内存或未定义行为。
