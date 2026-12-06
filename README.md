# cbfs_audit — Coreboot CBFS 固件静态安全审计组件

面向主板固件供应链安全准入平台的纯 C++17 静态检测组件：在解析不可信来源的
Coreboot ROM 镜像之前，对 Coreboot File System（CBFS）结构做静态安全审计，
精准识别针对固件解析器的典型攻击面。**仅使用 C++17 标准库，零外部依赖**，
通过 CMake 构建为静态库 `libcbfs_audit.a`，附带零依赖单元测试（CTest）、
命令行审计工具、畸形样本生成器与库嵌入示例。

## 能力概览

- 按 CBFS 规范解析**大端序** Master Header，支持两代魔数与版本：
  - 现代格式：魔数 `LARA`（`0x4C415241`），版本 `0x31100711` / `0x32100711`；
  - 遗留格式：魔数 `ORBC`（`0x4F524243`），版本 `0x31313131`。
- 主头定位三种方式：显式区域基址/头偏移、**尾部主头指针**（同时支持
  普通相对偏移与遗留 x86 top-aligned 绝对地址两种编码，即 ROM 映射于
  `2^32 - rom_size`）、u32 对齐魔数扫描。
- 沿对齐步进遍历全部 `cbfs_file`（魔数 `LARCHIVE`），解析文件名、
  `cbfs_file_attribute` TLV 属性链（含 `COMPRESSION` 属性）与
  `cbfs_stage`（28 字节 packed 子头：compression/entry/load/len/memlen）。
- 全链路防御式解析：所有线格式整数按大端解码；偏移/长度运算全部经
  64 位 checked 算术；任何读取前做边界检查；遍历/属性链带访问集合与
  迭代上限，结构畸形永不导致越界读或死循环。
- 检测的攻击面与稳定告警码见[覆盖矩阵](#攻击面覆盖矩阵)。

## 目录结构

```
CMakeLists.txt                 # 顶层 CMake：静态库 + 测试 + 工具 + 示例
include/cbfs_audit/cbfs_audit.hpp   # 公共 API（AuditOptions/AuditResult/Finding...）
src/cbfs_format.hpp           # CBFS 线格式常量、大端读写、checked/对齐工具
src/cbfs_auditor.cpp           # 头发现、遍历、属性链、stage、重叠、炸弹检测
src/cbfs_audit.cpp             # 结果模型、报告、文件加载、告警码名称
tests/test_framework.hpp       # 极简零依赖测试框架
tests/cbfs_sample_factory.hpp   # 合法镜像 + 全部畸形样本的唯一构造源
tests/test_cbfs.cpp            # 25 个测试用例 / 110 条断言
tools/cbfs_audit_cli.cpp       # cbfs-audit 命令行
tools/cbfs_sample_gen.cpp     # cbfs-make-samples 样本落盘工具
examples/embed_example.cpp     # 静态库嵌入示例
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（clang++/g++）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

产物：

- `build/libcbfs_audit.a` — 静态库（目标名 `cbfs_audit`，别名 `cbfs::audit`，
  公共头目录 `include/`）。
- `build/tests/cbfs_unit_tests` — 单元测试可执行文件（亦注册为 CTest 用例
  `cbfs_unit_tests`，另有 `run_cbfs_tests` 自定义目标）。
- `build/tools/cbfs-audit` — 命令行审计器；退出码 `0` 通过、`1` 拒绝、`2` 用法/IO 错误。
- `build/tools/cbfs-make-samples` — 生成 20 个样本到指定目录。
- `build/examples/cbfs-embed-example` — 库嵌入示例。

> macOS 沙箱说明：若 `/usr/bin/ar`、`/usr/bin/ranlib` 是指向缺失 Xcode.app 的
> `xcode-select` shim，顶层 CMake 会自动改用
> `/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`；编译器建议使用
> Command Line Tools 的 `clang++`（或评测环境 provision 的工具链目录）。

## 命令行用法

```sh
# 审计单个镜像（自动发现主头）
build/tools/cbfs-audit samples/legal.cbfs

# 对魔数/版本/截断样本使用显式主头偏移以获得最精确告警
build/tools/cbfs-audit samples/bad_header_magic.cbfs -H 0
build/tools/cbfs-audit samples/truncated_header.cbfs -H 0

# 显式 CBFS 区域基址与解压膨胀预算
build/tools/cbfs-audit image.bin --base 0x1000 --region-size 0x400000 \
    --max-ratio 64 --max-decomp 268435456

# 生成全部样本后逐一核验
build/tools/cbfs-make-samples samples
for f in samples/*.cbfs; do build/tools/cbfs-audit "$f" >/dev/null || echo "REJECT: $f"; done
```

## 库嵌入示例

```cpp
#include "cbfs_audit/cbfs_audit.hpp"

cbfs_audit::AuditOptions opts;
opts.max_expansion_ratio = 100;          // 解压体积/物理载荷膨胀比预算
// opts.region_base = 0;                 // 镜像内 CBFS 区域基址
// opts.header_offset = -1;              // -1 = 自动（尾部指针→魔数扫描）

cbfs_audit::AuditResult result = cbfs_audit::auditFile("rom.bin", opts);
if (!result.accepted) {
    for (const auto& f : result.findings)
        std::fprintf(stderr, "[%s] %s @0x%llx: %s\n",
                     cbfs_audit::severityName(f.severity),
                     cbfs_audit::findingCodeName(f.code),
                     static_cast<unsigned long long>(f.offset), f.message.c_str());
    // 阻断准入...
}
```

`AuditResult` 还提供 `files`（完整解析记录：文件名、类型、数据区间、属性、
stage 元数据）、`header`（主头信息与发现方式）、`hasCode()` / `countCode()`
与人类可读 `report()`。

## 攻击面覆盖矩阵

每个攻击面均有**合法镜像零误报基线**与**独立畸形样本 + 断言**（见
`tests/test_cbfs.cpp` 与 `tests/cbfs_sample_factory.hpp`）：

| 任务要求的攻击面 | 稳定告警码 | 构造样本 | 测试用例 |
| --- | --- | --- | --- |
| 主头魔数不符 | `CBFS_HEADER_MAGIC_MISMATCH` | `bad_header_magic.cbfs` | `bad_header_magic_rejected` |
| 主头版本异常 | `CBFS_HEADER_VERSION_UNSUPPORTED` | `bad_header_version.cbfs` | `bad_header_version_rejected` |
| 主头截断 | `CBFS_HEADER_TRUNCATED` | `truncated_header.cbfs`（20B） | `truncated_header_rejected` |
| 主头偏移越界 | `CBFS_HEADER_OFFSET_OUT_OF_BOUNDS` | `-H 0x10000` / 区域选项 | `explicit_header_offset_out_of_bounds` |
| 尾部指针越界 | `CBFS_HEADER_POINTER_OUT_OF_BOUNDS` | `header_pointer_oob.cbfs` | `trailing_pointer_out_of_bounds` |
| 主头指针自指 | `CBFS_HEADER_POINTER_SELF_REFERENCE` | `header_pointer_self.cbfs` | `trailing_pointer_self_reference` |
| 长度/头偏移 u32 回绕 | `CBFS_FILE_RANGE_WRAP` | `file_range_wrap.cbfs` | `file_range_unsigned_wrap_detected` |
| 文件区间越出 ROM | `CBFS_FILE_RANGE_OUT_OF_BOUNDS` | `file_range_oob.cbfs` | `file_range_out_of_bounds_detected` |
| 遍历零步长死循环 | `CBFS_WALK_ZERO_STEP` | `walk_zero_step.cbfs` | `walk_zero_step_loop_detected` |
| 遍历后向回退 | `CBFS_WALK_BACKWARD` | `walk_backward.cbfs` | `walk_backward_regression_detected` |
| 文件名缺失终止符 | `CBFS_FILENAME_UNTERMINATED` | `filename_unterminated.cbfs` | `filename_unterminated_detected` |
| 文件名路径穿越 | `CBFS_FILENAME_PATH_TRAVERSAL` | `filename_traversal.cbfs`（`../../etc/passwd`） | `filename_path_traversal_detected` |
| 属性链成环/零步长 | `CBFS_ATTRIBUTE_CHAIN_CYCLE` | `attr_cycle.cbfs`（attr len=0） | `attribute_chain_cycle_detected` |
| 属性长度越出文件头范围 | `CBFS_ATTRIBUTE_LENGTH_OUT_OF_RANGE` | `attr_length_oob.cbfs`（声明 64/实装 16） | `attribute_length_out_of_range_detected` |
| 文件/阶段物理区间重叠别名 | `CBFS_PAYLOAD_OVERLAP` | `payload_overlap.cbfs`（文件 B 头部藏于 A 数据区） | `payload_overlap_alias_detected` |
| 压缩解压炸弹（属性声明） | `CBFS_COMPRESSION_BOMB` | `compression_bomb.cbfs`（16B 物理→声明 4GiB） | `compression_bomb_detected` |
| stage 元数据膨胀 | `CBFS_COMPRESSION_BOMB` | `stage_compression_bomb.cbfs`（memlen=0xFFFFFFFF） | `stage_compression_bomb_detected` |
| 合法最小镜像零误报 | 无 findings，`verdict=PASS` | `legal.cbfs` | `legal_modern_minimal_zero_false_positives` 等 4 个合法用例 |
| 尾部相对/遗留指针合法路径 | 无 findings | `legal_relative_pointer.cbfs` / `legal_legacy_pointer.cbfs` | 两个指针发现用例 |

另有 `all_generated_samples_classified_correctly` 元测试：对 `buildAllSamples()`
生成的全部 20 个样本逐一断言——三个 `legal*` 必须 `accepted && findings.empty()`，
其余全部必须被拒绝；`expansion_budget_is_configurable` 验证膨胀预算可通过
`AuditOptions::max_expansion_ratio` 调整（阈值内不误报、超阈值必告警）。

## 设计与安全说明

- **不依赖任何外部库**：仅使用 `<cstdint>/<vector>/<string>/<set>/<optional>/
  <fstream>/<sstream>/<algorithm>/<cstring>` 等 C++17 标准库头。
- **内存安全**：解析器不把镜像偏移转成宿主指针解引用变长结构；所有读取先经
  `readable(offset, length)` 与 checked 加法；畸形输入不会触发越界读或异常逃逸
  （`auditBytes` 为 noexcept 风格的纯结果返回，文件读取错误产出 `CBFS_IO_ERROR`）。
- **遍历终止保证**：长度驱动链使用 64 位安全步进，并额外仿真 32 位解析器的
  回绕/回退；零步长、后向、重复偏移、超过 `max_files`/`max_attribute_records`
  均产生 Critical 告警并停止该链；独立的 64 字节对齐槽扫描补全被恶意长度打断的
  头部枚举，使区间重叠检测不依赖单一遍历路径。
- **误报控制**：文件名允许 `/` 层级分隔（如 `fallback/romstage`、`etc/cfg.bin`），
  仅拒绝 `..` 段、前导 `/`、反斜杠、盘符等真实穿越/逃逸特征；属性长度非 4 对齐、
  未知压缩算法等仅为 Warning，不阻断准入；`Info/Warning` 不影响 `accepted`，
  只有 `Error/Critical` 构成阻断。
- **规范对齐**：结构字段与 coreboot `cbfs.h`/`cbfs.md` 一致（主头 32B、
  `cbfs_file` 24B + 内联 NUL 文件名、属性 TLV 4 字节对齐、`cbfs_stage` 28B），
  压缩算法编号采用现行规范 none=0/LZMA=1/LZ4=2/ZSTD=3；压缩属性标签同时接受
  本组件规范 4CC `COMP` 与上游观测到的替代编码。

## 验证状态

- 干净重建（`-Wall -Wextra -Wpedantic -Wshadow`）零警告。
- `ctest`：`cbfs_unit_tests` 25/25 用例通过，110 条断言零失败。
- CLI 对 20 个落盘样本的退出码/判定与覆盖矩阵一致；静态库可被独立 C++17
  程序链接消费（见 `examples/embed_example.cpp`）。
