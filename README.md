# gsb-chained-fixups-audit

纯 C++17、零第三方依赖的 64 位小端 Mach-O `LC_DYLD_CHAINED_FIXUPS` 离线静态审计库。
面向 macOS / iOS 终端二进制审计管线，用于在不加载样本的前提下解析链式修正载荷，
并拦截伪造 `dyld_chained_starts_in_segment` 页起始、`next` 步长越界、`bind`
序数越界、`rebase` 目标越界以及修正槽位落入只读 `__TEXT` 等篡改行为。

## 目录结构

```
CMakeLists.txt                     # 静态库 + CLI + 单元测试（CTest）
include/gsb/chained_fixups_audit.hpp  # 唯一公共头文件（仅 C++17 标准库）
src/chained_fixups_audit.cpp      # 解析、解码与链式遍历实现
src/cli/main.cpp                  # 命令行审计工具 macho_chain_audit
tests/macho_fixture.hpp           # 内存合成 Mach-O 夹具与链字编码器
tests/test_chained_fixups.cpp     # 21 个单元测试 / 141 项断言
```

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接编译测试（无需 CMake）：

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -Itests \
    tests/test_chained_fixups.cpp src/chained_fixups_audit.cpp -o test_chained_fixups
./test_chained_fixups
```

CLI：

```bash
./build/macho_chain_audit /bin/ls /usr/bin/fm      # 支持 fat/universal，逐切片审计
echo $?                                             # 0=未发现错误；1=发现篡改/畸形；2=用法或 IO 错误
```

在仅有 Command Line Tools、`/usr/bin/ar` 等为 xcode-select 占位 shim 的精简
macOS 镜像中，`CMakeLists.txt` 会自动改用
`/Library/Developer/CommandLineTools/usr/bin` 下的真实 `ar/ranlib/ld`。

## 库 API 速览

```cpp
#include "gsb/chained_fixups_audit.hpp"
using namespace gsb::chained_audit;

std::vector<uint8_t> bytes = /* 读入 Mach-O */;
AuditReport report = auditMachO(bytes);                 // 单个薄 64 位 LE 切片
// 或：std::vector<AuditReport> reports = auditMachOFile("/path/to/bin"); // 自动处理 fat

for (const Issue& issue : report.issues) {
    // issue.code / severity / message / fileOffset / segmentName /
    // slotFileOffset / slotVmAddress / detail(序数或目标地址)
}
bool tampered = report.hasErrors();
```

`AuditReport` 同时回传解码后的 `segments`、`fixups` 头字段、`imports`
（三种导入格式的位域与符号串/addend）以及每条链的 `chains[].entries`
（`bind/auth/next/strideBytes/ordinal/addend/targetEncoded/high8/targetVmAddress`），
便于宿主做二次分析或告警渲染。`formatReport(report)` 提供与 CLI 一致的文本报告。

## 解析与校验范围

- Mach-O：校验 `MH_MAGIC_64`（小端）、头部与全部加载命令边界；解析全部
  `LC_SEGMENT_64`（名称、vm/file 区间、权限）与 `LC_DYLD_CHAINED_FIXUPS`
  的 `dataoff/datasize`；fat/universal 由 `auditMachOFile` 按架构切片。
- `dyld_chained_fixups_header`：解码 `fixups_version/starts_offset/
  imports_offset/symbols_offset/imports_count/imports_format/symbols_format`；
  所有偏移与表长一律 64 位安全运算，检查 32 位溢出，并要求三类内部区域与
  导入表完整落在 `[dataoff, dataoff+datasize)` 内。
- 导入表：支持 `DYLD_CHAINED_IMPORT(1)`、`DYLD_CHAINED_IMPORT_ADDEND(2)`、
  `DYLD_CHAINED_IMPORT_ADDEND64(3)` 的位域解码（`lib_ordinal` 8/16 位、
  `weak_import`、`name_offset` 23/32 位、32/64 位 addend）；符号名必须在
  链数据窗内以 `\0` 终止，否则报 `IMPORT_NAME_TRUNCATED` /
  `IMPORT_NAME_OFFSET_OUT_OF_RANGE`。`symbols_format=1(zlib)` 为零依赖库
  不支持的压缩池，会显式报 `SYMBOLS_FORMAT_COMPRESSED`。
- 链起始：解析 `dyld_chained_starts_in_image.seg_info_offset[]`（按
  `LC_SEGMENT_64` 顺序映射段）与每段 `dyld_chained_starts_in_segment`；
  `page_size` 仅接受 4096/16384；`page_start=0xFFFF` 跳过；`0x8000` MULTI
  起始按 `chain_starts[]` 列表带界解析；普通 `page_start` 不得越出页界。
- 指针格式：精确解码 `DYLD_CHAINED_PTR_64` / `DYLD_CHAINED_PTR_64_OFFSET`
  （bind 位于 bit63、12 位 `next` 位于 bit51..62、步进 ×4；rebase 为
  `target:36 + high8:8`，OFFSET 的目标按 `__TEXT` 镜像基址还原）与
  `DYLD_CHAINED_PTR_ARM64E`（bind bit62 / auth bit63、11 位 `next`、步进 ×8；
  普通 rebase 为 `target:43 + high8:8` 全 VM 地址；PAC auth rebase/bind
  使用 `target:32 runtimeOffset + diversity/addrDiv/key` 布局）。
  同时兼容历史编号（`PTR_64=0`、`PTR_64_OFFSET=1`、`ARM64E=5`）与当前 SDK
  编号（`ARM64E=1`、`PTR_64=2`、`PTR_64_OFFSET=6`、`USERLAND24=12`）；
  原始值 `1` 的编号冲突按 `cputype`（ARM64/X86_64）消歧。

## 拦截的篡改类别（IssueCode）

- 容器/载荷：`BAD_MACHO_MAGIC`、`BIG_ENDIAN_UNSUPPORTED`、
  `FAT_BINARY_USE_AUDIT_FILE`、`LOAD_COMMAND_*`、`SEGMENT_FILE_RANGE_*`、
  `FIXUPS_BLOB_OUT_OF_FILE`、`FIXUPS_HEADER_TRUNCATED`、
  `OFFSET_OVERFLOW_32`、`INTERNAL_OFFSET_OUT_OF_BLOB`、
  `IMPORT_TABLE_TRUNCATED`、`IMPORT_NAME_*`、`STARTS_*`、`BAD_PAGE_SIZE`、
  `UNSUPPORTED_POINTER_FORMAT` 等。
- 链遍历：`PAGE_START_OFFSET_OUT_OF_PAGE`、`PAGE_OUTSIDE_SEGMENT_FILE`、
  `CHAIN_ENTRY_OUT_OF_FILE`、`NEXT_STEP_LEAVES_PAGE`、
  `NEXT_STEP_LEAVES_SEGMENT_FILE`、`BACKWARD_OR_ZERO_STEP`、
  `CHAIN_LOOP_DETECTED`、`CHAIN_STEP_LIMIT_EXCEEDED`。
- 语义校验：`FIXUP_SLOT_IN_TEXT_SEGMENT`（链槽位于只读 `__TEXT`，即装载器
  写指针的目标位置非法）、`FIXUP_SLOT_IN_READONLY_SEGMENT`（警告）、
  `BIND_ORDINAL_OUT_OF_RANGE`（`ordinal >= imports_count`）、
  `REBASE_TARGET_OUTSIDE_SEGMENTS`（还原后的目标不在任何已映射段 VM 区间，
  排除 `__PAGEZERO` 占位段）。

注意：rebase 的**目标值**合法地指向 `__TEXT`（函数/常量指针很常见）；本库
拦截的是链**槽位（装载器写入位置）**落在 `__TEXT`，二者在测试
`test_rebase_target_in_text_is_legal` 与 `test_fixup_slot_in_text_segment`
中分别固化。

## 测试覆盖

`tests/test_chained_fixups.cpp` 使用 `tests/macho_fixture.hpp` 在内存中合成
结构自洽的 Mach-O，覆盖任务要求的全部场景：

- 合法 X86_64（`PTR_64_OFFSET` 4K 页、bind/rebase 混合链）与合法 ARM64E
  （16K 页、`arm64e` 位域、19 位 addend、PAC auth 条目），含新旧编号；
- 导入表序数越界（`BIND_ORDINAL_OUT_OF_RANGE`）；
- 页内 `next` 步长越界（x86_64 ×4 与 arm64e ×8 两种步进）；
- `__TEXT` 非法修正槽位（`FIXUP_SLOT_IN_TEXT_SEGMENT`）；
- 符号串截断与 name_offset 越界；
- 三种导入格式位域、偏移/表长 32 位溢出安全、坏页大小、未知指针格式、
  链步长预算、rebase 目标越界、fat 缓冲拒绝等加固用例；
- 可选的 `/bin/ls` 真实系统二进制冒烟（非 Mach-O 环境自动跳过）。

在本机 macOS 27 / Apple clang 21 上，CTest 全部通过；CLI 对 `/bin` 下
110 个 Mach-O 切片（x86_64 + arm64e/arm64e.x1，含 PAC 认证链）审计结果为
零错误，解码与系统 `dyld_info -fixups` 在标准条目上逐条一致。

## 边界

- 核心库面向单个 64 位小端薄 Mach-O；fat/universal 请使用 `auditMachOFile`。
- 仅解析未压缩（`symbols_format=0`）符号池；zlib 池显式报错而非静默误判。
- 不模拟装载器实际重定位/PAC 签名，只做离线结构与完整性审计。
