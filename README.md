# gsb-elf-audit — ELF64 动态链接安全审计库

面向 Linux 软件供应链安全网关 / 特权程序准入服务的**零外部依赖 C++17**
ELF64 动态链接安全审计库。直接解析原始 ELF64 字节镜像（无需 libelf、无需
Linux 头文件、核心审计不触碰文件系统），在制品部署到生产宿主机之前阻断：

- **共享库劫持面**：`DT_RPATH` / `DT_RUNPATH` 注入（空段 `:`、`.`、`..`、
  `/tmp`、`/var/tmp`、`/dev/shm`、未受控 `$ORIGIN/..` 穿越）、被篡改的
  `PT_INTERP`、未授权 `DT_AUDIT` / `DT_DEPAUDIT`；
- **GOT 覆写弱防护**：核验 `PT_GNU_RELRO` + `DT_BIND_NOW` / `DF_BIND_NOW` /
  `DF_1_NOW` 同时具备才判定 Full RELRO，并校验 RELRO 区间完整覆盖
  `.got` / `.got.plt` / `.dynamic` / `.init_array`，且 `ET_DYN`（PIE）开启；
- **符号版本绑定混淆**：解析 `.gnu.version`（`DT_VERSYM`）与
  `.gnu.version_r`（`DT_VERNEED`），拦截关键安全导入符号
  （`EVP_DigestVerify`、`getpwnam`、`pam_authenticate`）缺失真实版本绑定
  （`VER_NDX_GLOBAL`）以及版本表索引越界 / 链损坏。

所有偏移与长度均经边界与溢出校验，畸形 / 对抗性镜像只会产生结构化报告，
不会越界读取或崩溃（单元测试含全前缀截断扫描与 4000 次随机变异 fuzz，
并通过 ASan + UBSan 验证）。

## 目录结构

```
include/gsb/elf_audit.hpp   # 公共 API：AuditReport / AuditOptions / Finding / Rule
src/elf_audit.cpp           # 严格解析器 + 策略引擎 + RELRO/版本审计 + JSON
tests/elf_builder.hpp       # 测试用确定性 ELF64 夹具构造器（header-only）
tests/test_elf_audit.cpp    # 单元测试（5 个规定场景 + 边界/fuzz，共 5700+ 断言）
tools/elf_audit_cli.cpp     # 命令行审计工具（人类可读 / --json）
tools/gen_fixtures.cpp      # 生成 CTest 端到端用的合成 ELF 夹具
CMakeLists.txt              # 库 / 测试 / CLI / 夹具生成 + CTest
```

## 构建

要求 C++17 编译器（Apple Clang / GCC / Clang 均可）与 CMake ≥ 3.16。
库、测试与工具均以任务要求的零告警标志编译：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

编译命令实际包含 `-std=c++17 -Wall -Wextra -Wconversion -Werror`
（`CMAKE_CXX_EXTENSIONS=OFF`），当前环境下全部目标零告警通过。

也可绕过 CMake 直接以嵌入方式编译（单实现 TU + 公共头）：

```bash
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
        -Iinclude tests/test_elf_audit.cpp src/elf_audit.cpp \
        -o ./gsb_test
```

> 说明：在无头 macOS 沙箱中 `/usr/bin/ar`、`/usr/bin/ranlib` 可能是
> xcode-select 垫片且无活动开发者目录；`CMakeLists.txt` 会在 `APPLE` 下
> 自动优先选用 `/Library/Developer/CommandLineTools/usr/bin` 中的真实
> archiver。Linux 构建不受影响。

## 命令行使用

```bash
./build/elf_audit <elf-file>            # 人类可读报告
./build/elf_audit --json <elf-file>     # 机器可读 JSON（供扫描服务消费）
./build/elf_audit --privileged <elf>    # SUID/SGID/高危服务严格画像
./build/elf_audit --strict <elf>        # RELRO/PIE 缺口也判定为拒绝
./build/elf_audit --allowed-interp /path/ld.so --allowed-audit /opt/audit.so <elf>
```

退出码即网关判定：`0 = ALLOW`，`2 = WARN`（默认策略下的加固缺口告警），
`1 = DENY`（劫持 / 损坏 / 未授权绑定 / 读失败），`3 = 用法错误`。

端到端夹具由 `gen_elf_fixtures` 生成到 `build/fixtures/`，CTest 对 7 个
夹具逐一校验退出码：合规 Full RELRO+PIE 放行（0）、`DT_RPATH=/tmp:.`
拦截（1）、仅 Partial RELRO 缺 `BIND_NOW` 告警（2）、恶意 `PT_INTERP`
拦截（1）、`.gnu.version` 索引越界拒绝（1）、`DT_AUDIT` 劫持拦截（1）、
RELRO 覆盖缺口告警（2）。

## 库 API 示例

```cpp
#include "gsb/elf_audit.hpp"
#include <vector>

std::vector<std::uint8_t> image = /* 原始 ELF64 字节 */;

gsb::elfaudit::AuditOptions options;
options.privileged = true;  // SUID / 高危服务：加固缺口升级为阻断

const gsb::elfaudit::AuditReport report =
    gsb::elfaudit::auditBytes(image.data(), image.size(), options);

if (report.denied()) {
  for (const auto& finding : report.findings) {
    // finding.code  稳定机器码，如 GSB_ELF_SEARCHPATH_WORLD_WRITABLE
    // finding.severity / blocking / target / message / offset
  }
}

// 或直接审计文件：
// auto report = gsb::elfaudit::auditFile("/path/to/binary", options);
// 序列化：std::string json = gsb::elfaudit::toJson(report);
```

`AuditReport` 提供 `allowed() / warned() / denied()`、`has(Rule)`、
`find(Rule)`、`count(Severity)` 与 `summary()`；`ElfInfo` 暴露解析出的
`programHeaders`、`sections`、`dynamic`、`rpath/runpath/needed/soname/
audit/deaudit`、`interpreter`、RELRO/ NOW 标志与 `criticalBindings`。

## 判定策略

| 类别 | 规则码（`Rule`） | 默认处置 |
| --- | --- | --- |
| ELF 标识/头/表越界、溢出 | `GSB_ELF_IDENT_*` / `PHDR_*_OOB` / `SHDR_*_OOB` / `DYNAMIC_*` / `DYNSTR_OOB` / `DYNSYM_OOB` / `STRING_OFFSET_OOB` | DENY（Critical） |
| RPATH/RUNPATH 空段/相对路径 | `GSB_ELF_SEARCHPATH_EMPTY_SEGMENT` / `_RELATIVE` | DENY |
| RPATH/RUNPATH 指向 `/tmp`、`/var/tmp`、`/dev/shm` | `GSB_ELF_SEARCHPATH_WORLD_WRITABLE` | DENY |
| `..` / `$ORIGIN/..` 穿越 | `GSB_ELF_SEARCHPATH_PARENT_TRAVERSAL` | DENY |
| 危险/非标准 `PT_INTERP` | `GSB_ELF_INTERP_UNSAFE` / `INTERP_NOT_ALLOWED` | DENY |
| 未授权/危险 `DT_AUDIT`、`DT_DEPAUDIT` | `GSB_ELF_AUDIT_UNAUTHORIZED` / `AUDIT_UNSAFE` | DENY（默认零信任） |
| 无 `PT_GNU_RELRO` | `GSB_ELF_RELRO_MISSING`（High） | 默认 WARN；`--strict`/`privileged` 下 DENY |
| 有 RELRO 但无任何 NOW 标记（Partial RELRO） | `GSB_ELF_BIND_NOW_MISSING`（High） | 同上 |
| RELRO 未覆盖关键段 | `GSB_ELF_RELRO_COVERAGE_GAP`（High） | 同上 |
| 非 PIE（`ET_EXEC`） | `GSB_ELF_PIE_DISABLED`（Medium） | 同上 |
| `.gnu.version` 条目不足/越界 | `GSB_ELF_VERSYM_OOB` | DENY |
| `.gnu.version_r` 链越界/环损坏 | `GSB_ELF_VERNEED_CORRUPT` | DENY |
| 关键符号版本索引不在 Verneed 表 | `GSB_ELF_VERSION_INDEX_OOR` | DENY |
| 关键安全导入绑定 `VER_NDX_GLOBAL/LOCAL` 或无版本表 | `GSB_ELF_KEY_SYMBOL_UNVERSIONED` | DENY |

解释器采用“精确允许列表 + 可信系统前缀（`/lib`、`/lib64`、`/usr/lib`、
`/usr/lib64`、`/usr/local/lib`）+ 已知加载器名（`ld-linux*`、
`ld-musl-*`、`ld.so`、`ld-elf.so.1`）”双重启发式；审计模块默认必须命中
`AuditOptions.allowedAuditModules`。`AuditOptions` 的允许列表、关键符号集合、
全局可写目录前缀均可由嵌入方按生产策略覆盖。

## 测试覆盖

`tests/test_elf_audit.cpp` 内置轻量断言运行器（无外部测试框架依赖），
每个用例通过 `tests/elf_builder.hpp` 精确构造 ELF64 镜像：

1. `compliant_full_relro_pie_allows` — Full RELRO + PIE + 标准解释器 +
   `$ORIGIN/lib` RUNPATH + 三关键符号绑定 `GLIBC_2.34` → `ALLOW`；
2. `rpath_tmp_dot_hijack_blocked` — `DT_RPATH=/tmp:.` 同时命中可写目录与
   相对段；另覆盖 `:` 空段、`$ORIGIN/..`、`/var/tmp`、`/dev/shm`；
3. `partial_relro_missing_bindnow_warns` — 仅有 `PT_GNU_RELRO` 无 NOW 标记
   → High 级 `BindNowMissing`、默认 `WARN`，`--strict`/特权画像升级 DENY；
   另覆盖无 RELRO 与三种 NOW 标记等价性；
4. `malicious_pt_interp_blocked` — `/tmp/evil-ld-linux.so`、
   `/opt/attacker/ld-linux...`、`./ld.so` 均拦截，标准 aarch64 解释器放行；
5. `gnu_version_index_oob_rejected` — 关键符号 versym=9（Verneed 仅声明
   索引 2）→ `VersionIndexOutOfRange`；另覆盖 versym 截断、Verneed 链
   损坏、`VER_NDX_GLOBAL` 未版本化、完全无版本表。

此外包含审计模块策略、RELRO 覆盖缺口、PIE 关闭、元数据提取、畸形输入
（空/垃圾/截断/ELF32/伪造 `e_phoff`/全前缀扫描）、`auditFile` 往返、
4000 次变异 fuzz 与可选段缺失布局用例。

## 范围与边界

- 目标为 **ELF64**（`EI_CLASS=2`），支持小端与大端解码；ELF32 明确拒绝。
- 审计基于字节镜像与路径字符串策略，不解析重定位、不加载、不执行目标文件，
  适合在隔离的扫描服务中处理不可信制品。
- 路径策略为静态生产规则；不替代运行时 `LD_*` 环境管控、文件权限与
  SUID/能力位检查（`AuditOptions.privileged` 用于由上层传入特权画像）。
