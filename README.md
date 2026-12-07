# somgate — HP-UX SOM 容器静态一致性审计库

`somgate` 是一个**纯 C++17 标准库**实现的 HP-UX SOM（System Object Model）
可执行/目标文件容器静态检测库，面向二进制安全网关与镜像准入审核服务。
库在**不执行、不加载、不映射**目标镜像的前提下，对 SOM 主头、辅助头、
空间/子空间字典、重定位修复表与字符串符号表做严格边界与一致性审计，
对畸形结构化攻击样本输出**确定性的拒绝结论**与稳定的机器可读诊断码。

除 C++ API 外，仓库同时提供：

- 静态库目标 `somgate`（`libsomgate.a`，无第三方依赖）；
- 稳定 C ABI（`include/somgate/som_gate_c.h`），可供 C/Go/Rust/Python 等 FFI 嵌入；
- 命令行工具 `somgate`（兼容别名 `som-audit`、`som-check`），支持人类报告、
  确定性 JSON / JSONL 与标准退出码；
- 零依赖自测套件 `somgate_tests`（870 项断言，覆盖合法镜像与全部攻击类别、
  C ABI、随机/变异模糊与 CLI 端到端），并注册到 CTest；
- `samples/` 下 10 个确定性样本（1 个合法 + 9 个攻击/畸形）。

## 审计的攻击类别

| 任务要求 | 检测规则 | 典型诊断码 |
| --- | --- | --- |
| 空间字典区间重叠 | 空间→子空间字典切片区间重叠；同一 `space_index` 内子空间地址区间 `[start,start+length)` 重叠；声明的各表字节区间互相重叠（恶意偏移重叠） | `SOM_E_SPACE_SLICE_OVERLAP`、`SOM_E_SUBSPACE_ADDR_OVERLAP`、`SOM_E_REGION_OVERLAP` |
| 重定位目标越界 | 每个 fixup 的 `subspace_offset` 必须落在所属子空间 `length` 内；fixup 的主符号索引必须 `< symbol_total`；子空间/空间声明的 fixup 切片不得超出重定位表 | `SOM_E_RELOC_TARGET_OOB`、`SOM_E_RELOC_SYMBOL_OOB`、`SOM_E_FIXUP_SLICE_OOB`、`SOM_E_LOADER_FIX_SLICE_OOB` |
| 整数回绕 / 维度乘积溢出 | 所有 `offset+length`、`index+count`、`count*record_size` 均用 64 位溢出安全运算；识别 32 位回绕签名与超过记录数上限的维度洪泛 | `SOM_E_DIMENSION_OVERFLOW`、`SOM_E_OFFSET_WRAP`、`SOM_E_TABLE_COUNT_LIMIT`、`SOM_E_SUBSPACE_ADDR_WRAP` |
| 非法字符串索引 | 空间/子空间 `name_pt` 与符号 `name_pt` 均为字符串表字节偏移：必须 `< 表大小` 且在表内存在 NUL 终止；字符串表缺失时的非零索引同样拒绝 | `SOM_E_STRING_INDEX_OOB`、`SOM_E_STRING_NOT_TERMINATED`、`SOM_E_STRING_TABLE_UNAVAILABLE` |
| 基础结构健壮性 | 空输入、主头截断、未知 SOM 身份（`system_id`/`a_magic`）、任一声明表范围超出镜像、子空间→空间引用越界、文件初始化 extent 越界 | `SOM_E_EMPTY_INPUT`、`SOM_E_HEADER_TRUNCATED`、`SOM_E_BAD_MAGIC`、`SOM_E_BAD_SYSTEM_ID`、`SOM_E_TABLE_OUT_OF_RANGE`、`SOM_E_SUBSPACE_SPACE_REF_OOB`、`SOM_E_SUBSPACE_FILE_EXTENT_OOB` |

所有 Critical 发现都会使结论为 `REJECT`；Warning（如重复空间号、覆盖间隙、
入口引用、校验和相关的可选观察）不改变准入结论，但仍出现在报告中。
报告中的 findings 按 `(code, offset, index, detail)` 稳定排序，JSON 键序固定，
因此同一输入在同一版本下的输出字节级可复现（已用 `cmp` 验证）。

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（已在 Apple Clang 21 / macOS arm64
与常见 Linux GCC/Clang 上按标准 C++17 编写）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 直接运行自测（含 CLI 端到端）
./build/somgate_tests

# 重新生成 samples/ 下的确定性样本
./build/somgate_make_samples samples
```

常用 CMake 选项：`-DSOMGATE_BUILD_TESTS=OFF`（仅库+CLI）、
`-DSOMGATE_WERROR=ON`（警告即错误）。安装：`cmake --install build`
会安装 `libsomgate.a`、`somgate` 与公共头。

内存安全验证（可选）：

```sh
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build build-san -j && ASAN_OPTIONS=detect_leaks=0 ./build-san/somgate_tests
```

当前结果：870 项检查全部通过，ASan/UBSan 无诊断；另对 300 个随机字节缓冲与
200 组合法镜像随机变异执行了模糊审计，审计器均安全返回。

## 命令行用法

```sh
# 人类可读报告；退出码 0=全部接受，1=存在拒绝，2=用法/IO 错误
./build/somgate samples/valid_exec.som
./build/somgate --json samples/attack_reloc_target_oob.som
./build/somgate --jsonl samples/valid_exec.som samples/attack_string_index.som
./build/somgate --quiet samples/*.som          # 每行 "<path>: ACCEPT|REJECT"
./build/somgate --max-records 1000000 --max-bytes 268435456 image.som
```

单文件 `--json` 输出一个报告对象；多文件 `--json` 输出 JSON 数组；
`--jsonl` 每行一个紧凑报告。示例（攻击样本）：

```json
{
  "schema": "somgate-report/1",
  "verdict": "REJECT",
  "critical_count": 1,
  "summary": { "recognized": true, "magic": 263, "space_total": 1,
               "subspace_total": 2, "symbol_total": 2, "fixup_total": 2,
               "actual_size": 786 },
  "findings": [
    { "code": "SOM_E_RELOC_TARGET_OOB", "rule": "relocation-target",
      "severity": "critical", "offset": 738, "index": 0,
      "detail": "fixup 0 target offset 0xffff is outside subspace 0 length 0x100" }
  ]
}
```

网关可直接以退出码作为准入信号（`0` 放行、`1` 拒绝并记录 JSON、`2` 按基础设施
错误处理），也可解析 JSON 中的 `findings[].code` 做细分处置/告警。

## C++ 嵌入示例

```cpp
#include "somgate/som_gate.hpp"
#include <fstream>
#include <iterator>

somgate::AuditReport audit_path(const std::string& path) {
    somgate::AuditOptions opts;          // 默认可安全用于对抗输入
    opts.max_records_per_table = 1'000'000;
    opts.max_file_bytes = 256ull * 1024 * 1024;
    return somgate::audit_file(path, opts);   // 只读，不执行
}

// 或对网关已读入内存的镜像：
somgate::AuditReport report = somgate::audit_memory(buf.data(), buf.size());
if (report.rejected()) {
    for (const auto& f : report.findings) {
        // f.code / f.rule / f.offset / f.index / f.detail
    }
    std::string json = report.to_json();      // 确定性报告
}
```

`audit_memory` 可重入、无全局可变状态；所有解析通过 `src/byte_reader.hpp`
的边界检查读取器完成，维度计算全部经过溢出安全的 `checked_add/checked_mul`。

## C ABI（跨语言网关）

```c
#include "somgate/som_gate_c.h"
somgate_report_t* r = somgate_audit_file("/incoming/image.som");
if (somgate_report_verdict(r) == SOMGATE_REJECT) {
    char* json = somgate_report_json(r);     /* 调用方用 somgate_free_string 释放 */
    /* ... */
    somgate_free_string(json);
}
somgate_report_free(r);
```

Python ctypes 亦可直接加载 `libsomgate.a` 链接出的共享/可执行导出或自行链接
静态库；`somgate_report_code(r, i)` 提供稳定码访问。

## 格式依据与布局

线格式为大端（HP-PA）。库内固化的关键偏移（见 `src/som_layout.hpp`）对照
HP-UX `a.out(4)` 手册、历史 Linux `include/linux/som.h` 与 binutils
`include/som/aout.h` 外部线结构：

- 主头 116 字节：`system_id@0x00 u16`、`a_magic@0x02 u16`、`version_id@0x04`、
  双字时间戳 `@0x08`；入口三元组 `@0x10/0x14/0x18`；辅助头
  `loc@0x1C/size@0x20`；空间字典 `loc@0x2C/total@0x30`（记录 32B）；
  子空间字典 `loc@0x34/total@0x38`（记录 40B）；loader fixup `@0x3C/0x40`；
  空间字符串表 `@0x44/0x48`；符号字典 `loc@0x54/total@0x58`（记录 24B，
  `name_pt@+4`）；fixup 表 `loc@0x5C/total@0x60`（记录 20B，
  `subspace_offset@+4`、`symbol_index_one@+8`）；符号字符串表 `@0x64/0x68`；
  `checksum@0x70`。核心 60 字节前缀在更短头部中也可解析。
- 已知身份：`system_id` `0x020B/0x0210/0x0214`（PA-RISC 1.0/1.1/2.0）；
  `a_magic` `0x0104/0x0106/0x0107/0x0108/0x010B/0x010D/0x010E`
  （库执行/非共享执行/共享执行/按需加载/动态库/共享库/可重定位）。
- 字符串表为 NUL 结尾字节串序列，`name_pt` 为表内字节偏移；空间与子空间名
  共用空间字符串表，符号名使用符号字符串表。

## 目录

```
include/somgate/som_gate.hpp    公共 C++17 API
include/somgate/som_gate_c.h    稳定 C ABI
src/som_layout.hpp               SOM 线格式偏移/常量（权威布局）
src/byte_reader.hpp              边界安全 BE 读取与溢出安全算术/JSON 转义
src/som_audit.cpp                审计引擎、规则、确定性 JSON 报告
src/c_api.cpp                    C ABI 实现
tools/somgate_cli.cpp            命令行网关工具
tools/make_samples.cpp           确定性样本生成器（开发/演示）
tests/som_fixture.hpp            合法/攻击 SOM 样本构造器
tests/test_som_gate.cpp          零依赖自测 + CTest
samples/                         预置确定性样本
```

## 集成建议与边界

- 准入服务应在**隔离进程/容器**中调用库或 CLI，并设置 `max_file_bytes` 与
  `max_records_per_table` 上限；库本身不分配与镜像同阶的可变结构以外的资源，
  所有循环次数受表计数与上限约束。
- 本库是静态一致性审计，不模拟 PA-RISC 指令、不验证校验和密码学正确性
  （`AuditOptions::verify_checksum` 为预留开关），也不替代完整反汇编/行为分析；
  其目标是在解析器层面确定性拦截题目所列的结构化畸形攻击。
- 报告码字符串属于集成契约，版本升级时保持稳定；新增规则使用新码而非复用旧码。
