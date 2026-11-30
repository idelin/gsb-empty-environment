跨架构嵌入式固件安全准入平台与 ELF64 二进制静态链接审核模块在接收不可信 MIPS64/AArch64/ARM 目标文件或共享库前，需要对其 ELF64 扩展节区计数（`SHN_XINDEX`）、`SHT_SYMTAB_SHNDX` 扩展符号节区索引表及架构专用属性节（`.MIPS.abiflags` 与 `.ARM.attributes`）执行静态安全审计，阻断攻击者利用 `e_shnum == 0` / `SHN_XINDEX` 构造节表截断与 `SHT_SYMTAB_SHNDX` 越界索引诱发链接器/解析器越界读、通过畸形 `.MIPS.abiflags` 或可执行 `PT_MIPS_ABIFLAGS` 伪造架构特征，或在 `.ARM.attributes` 子节中构造 ULEB128 溢出、长度越界与尾部藏毒绕过二进制安全基线核验。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

## 实现概览

本仓库交付一个零第三方依赖、可直接嵌入准入链路的 C++17 静态库 `elfaudit`。

- 公共接口：`include/elfaudit/elf_audit.h`
- 审计实现：`src/elf_audit.cpp`
- 攻防单元测试：`tests/elf_audit_tests.cpp`（内存合成 ELF64，无需外部工具链）
- 构建配置：`CMakeLists.txt`（静态库 + CTest 目标，统一开启
  `-std=c++17 -Wall -Wextra -Wconversion -Werror -pedantic`）

### 审计能力

1. **ELF64 头与扩展节区计数**
   - 校验魔数、`ELFCLASS64`、小端/大端、`e_machine`（MIPS/ARM/AArch64）。
   - 处理 `e_shnum == 0` 时从 `shdr[0].sh_size` 读取真实节数（强制
     `SHT_NULL` 且不超过策略上限 `AuditPolicy::max_sections`）。
   - 处理 `e_shstrndx == SHN_XINDEX` 时从 `shdr[0].sh_link` 取真实字符串表
     索引，校验其为 `[1, real_shnum)` 内的 `SHT_STRTAB`。
   - 所有节/程序头/符号偏移均做 64 位加法与乘法溢出及物理缓冲边界检查，
     `SHT_NOBITS` 不按文件载荷校验。
2. **`SHT_SYMTAB_SHNDX` 一致性**
   - 强制 `sh_entsize == 4`、条目数与关联符号表精确相等、每个符号表至多
     绑定一个扩展索引节（经 `sh_link` 反向关联）。
   - `st_shndx == SHN_XINDEX` 时必须存在扩展表，且 `xndx` 落在
     `[SHN_LORESERVE, real_shnum)`；普通符号对应的扩展槽必须严格为 `0`，
     分别精准上报 `SYMTAB_SHNDX_OUT_OF_BOUNDS` 与 `SYMTAB_SHNDX_DESYNC`。
3. **MIPS `.MIPS.abiflags` / `PT_MIPS_ABIFLAGS`**
   - 强制 24 字节、`sh_addralign == 8`、节不可写不可执行；程序头存在时
     偏移/尺寸与节精确一致且权限仅 `PF_R`。
   - 校验 `version == 0`、`flags2 == 0`、`gpr_size == AFL_REG_64`、
     `isa_level` 合法且与 `e_flags` 的 `EF_MIPS_ARCH` 一致
     （`MIPS_ABI_HEADER_CONFLICT`），`fp_abi` 取值 `0..7` 并按策略拦截
     软浮点/遗留浮点 ABI（`MIPS_ABIFLAGS_INVALID`）。
4. **ARM `.ARM.attributes` 分层 TLV**
   - 校验格式版本 `'A'`、厂商节/子节长度边界、NUL 终止与零前进/尾部残留
     （`ARM_ATTR_TAIL_SMUGGLING`）。
   - 带 64 位溢出保护与非规范冗余编码拦截的 ULEB128 解码器，区分数值型与
     字符串型标签，拦截未知标签失同步、同 `Tag_File` 冲突重复属性，以及违反
     栈对齐/非对齐访问基线的属性（`ARM_ATTR_POLICY_VIOLATION`）。

### 构建与测试

```sh
cmake -S . -B build -G "Unix Makefiles"
cmake --build build
ctest --test-dir build --output-on-failure
```

在沙箱 macOS 镜像中若 `/usr/bin/ar` 为失效的 xcrun 包装器，CMake 会自动
改用 `/Library/Developer/CommandLineTools/usr/bin/ar` 与 `ranlib`。

### 最小用法

```cpp
#include "elfaudit/elf_audit.h"

elfaudit::AuditReport report = elfaudit::audit_elf64(bytes, policy);
if (!report.passed()) {
  for (const auto& finding : report.findings) {
    // finding.code / finding.severity / finding.message / finding.offset
  }
}
```

`audit_elf64` 对畸形输入保证不抛异常、不越界，所有结构问题均通过
`AuditReport::findings` 返回；`AuditReport::has_code(...)` 便于准入网关按
稳定的 `AuditFindingCode` 做精准阻断。

1. **ELF64 头、`SHN_XINDEX` 扩展节区计数与 `SHT_SYMTAB_SHNDX` 索引表一致性审计**：解析 ELF64 头（魔数 `\x7FELF`、`EI_CLASS == ELFCLASS64`、同时支持小端 `ELFDATA2LSB` 与大端 `ELFDATA2MSB`、`e_machine` 覆盖 `EM_MIPS (8)`、`EM_ARM (40)` 与 `EM_AARCH64 (183)`）；按 ELF64 gABI 规范处理扩展节区计数：当 `e_shnum == 0 && e_shoff != 0` 时从 `shdr[0].sh_size` 读取真实节数（强制 `shdr[0].sh_type == SHT_NULL` 且不超过策略上限）；当 `e_shstrndx == SHN_XINDEX (0xFFFF)` 时从 `shdr[0].sh_link` 读取真实字符串表节索引并校验其类型为 `SHT_STRTAB` 且在 `[1, real_shnum)` 内；扫描全部 `SHT_SYMTAB (2)` / `SHT_DYNSYM (11)` 及其通过 `sh_link` 绑定的 `SHT_SYMTAB_SHNDX (18)` 节（强制 `sh_entsize == 4`、扩展索引条目数精确等于关联符号表条目数、且每个符号表至多绑定 1 个扩展索引节）；逐条核验符号 `st_shndx`：若 `st_shndx == SHN_XINDEX`，必须存在关联 `SHT_SYMTAB_SHNDX` 且对应 32 位扩展索引 `xndx` 满足 `xndx >= SHN_LORESERVE (0xFF00)` 且 `xndx < real_shnum`；若 `st_shndx != SHN_XINDEX` 且存在扩展索引节，对应槽位必须严格为 `0`（精准拦截 `SYMTAB_SHNDX_OUT_OF_BOUNDS` 与 `SYMTAB_SHNDX_DESYNC`）。
2. **`.MIPS.abiflags` (`SHT_MIPS_ABIFLAGS = 0x7000002A`) 结构完整性与架构一致性审计**：当目标为 `EM_MIPS` 且存在 `SHT_MIPS_ABIFLAGS` 节或 `PT_MIPS_ABIFLAGS (0x70000003)` 程序头时，强制该节长度精确为 `24` 字节、`sh_addralign == 8`、`sh_flags` 不得置位 `SHF_WRITE` 或 `SHF_EXECINSTR`（存在程序头时强制其文件偏移/尺寸与节精确一致且 `p_flags` 仅含 `PF_R`）；按目标端序解析 24 字节 `Elf_Internal_ABIFlags_v0`（`version`、`isa_level`、`isa_rev`、`gpr_size`、`cpr1_size`、`cpr2_size`、`fp_abi`、`isa_ext`、`ases`、`flags1`、`flags2`），强制 `version == 0`、`flags2 == 0`、`gpr_size == AFL_REG_64 (2)`、`isa_level` 为合法 MIPS ISA 且与 `e_flags` 中的 `EF_MIPS_ARCH` 一致（阻断 `MIPS_ABI_HEADER_CONFLICT`），校验 `fp_abi` 属于规范值 `0..7` 并在策略禁止遗留/软浮点 ABI 时精准告警（`MIPS_ABIFLAGS_INVALID`）。
3. **`.ARM.attributes` (`SHT_ARM_ATTRIBUTES = 0x70000003`) 分层 TLV、ULEB128 防溢出与尾部藏毒审计**：当存在 `SHT_ARM_ATTRIBUTES` 节时，校验首字节格式版本精确为 `'A' (0x41)`；顺序解析顶层 Vendor Section（4 字节目标端序 `section_length >= 5`、NUL 终止 `vendor_name` 与子节载荷），严厉拦截 `section_length` 越出父节边界、长度不足导致零前进死循环或节尾残留未解析隐藏字节（`ARM_ATTR_TAIL_SMUGGLING`）；对 `vendor_name == "aeabi"` 节递归解析 Sub-section（1 字节 `tag` 仅允许 `Tag_File=1`/`Tag_Section=2`/`Tag_Symbol=3` + 4 字节 `sub_length >= 5` + 属性流，其中 `Tag_Section`/`Tag_Symbol` 头部带以 `0` 终止的 ULEB128 目标索引列表）；实现带 64 位溢出保护与非规范冗余编码拦截的 ULEB128 解码器，按 ARM EABI 规范精确区分数值型（ULEB128）与字符串型属性（如 `Tag_CPU_raw_name=4`、`Tag_CPU_name=5`、`Tag_compatibility=32`、`Tag_also_compatible_with=65`、`Tag_conformance=67`，NUL 终止无越界）；拦截同一 `Tag_File` 内冲突重复属性、未知标签长度失同步，以及违反调用方安全基线的危险栈对齐或非对齐访问属性（如强制对齐策略下 `Tag_ABI_align_preserved (24) == 0`）。

交付头文件、源码、构建配置与单元测试，覆盖合法小端/大端 MIPS64（含 `SHN_XINDEX`、`SHT_SYMTAB_SHNDX` 与合规 `.MIPS.abiflags`）及 ARM/AArch64（含合规 `.ARM.attributes` `aeabi` 子节）全量通过、`SHT_SYMTAB_SHNDX` 条目越出 `real_shnum` 或与非 `SHN_XINDEX` 符号槽位失步、伪造 `SHN_XINDEX` 指向低节号、`.MIPS.abiflags` 长度异常或与 `e_flags` 冲突及可执行权限越权、`.ARM.attributes` ULEB128 溢出/子节长度越界/节尾藏匿隐藏字节，以及违反栈对齐安全基线等攻防场景。
