macOS 二进制恶意代码静态分析与安全准入引擎在反汇编 Mach-O 64 位二进制前，需要对其 `__TEXT` 可执行节区与 `__LINKEDIT` 中的 `LC_FUNCTION_STARTS`、`LC_DATA_IN_CODE`、`LC_ENCRYPTION_INFO_64` 及 `LC_MAIN` 元数据进行交叉一致性审计，防御恶意样本利用畸形超长 ULEB128 触发反汇编器溢出、伪造 `LC_FUNCTION_STARTS` 指向非可执行段或未对齐指令边界以隐藏真实后门函数（Code Cave / Shadow Function），以及利用 `cryptid != 0` 或重叠 `LC_DATA_IN_CODE` 遮蔽恶意 Shellcode。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **Mach-O 64 位段/节布局与 `LC_MAIN`/`LC_ENCRYPTION_INFO_64` 边界校验**：解析 `mach_header_64`（支持 `CPU_TYPE_ARM64` 与 `CPU_TYPE_X86_64`）及所有 Load Commands，校验 `__TEXT` 与 `__LINKEDIT` 段文件偏移与虚拟地址无重叠不越界；解析 `__TEXT,__text` 等带 `S_ATTR_PURE_INSTRUCTIONS`/`S_ATTR_SOME_INSTRUCTIONS` 节区范围；核验 `LC_MAIN` 的 `entryoff` 精确落于 `__TEXT` 可执行节区内（ARM64 必须 4 字节对齐）；若存在 `LC_ENCRYPTION_INFO_64`，校验 `[cryptoff, cryptoff + cryptsize)` 落于 `__TEXT` 内且当 `cryptid != 0` 时标记未解密逃逸扫描告警。
2. **`LC_FUNCTION_STARTS` 严格 ULEB128 增量解码与可执行边界审计**：定位 `LC_FUNCTION_STARTS` 在 `__LINKEDIT` 中的原始字节流，实现严格 10 字节上限 ULEB128 解码器（拒绝超长编码、64 位累加溢出与未以 `0x00` 正常终止的截断流）；按规范从 `__TEXT.vmaddr` 起累加偏移还原每个函数入口地址，严格校验：(a) 所有非零增量使函数地址严格递增；(b) ARM64 架构下每个函数入口必须 4 字节对齐；(c) 每个函数入口必须落于某个合法可执行节区内，严禁指向 `__DATA`/`__LINKEDIT` 或节区间隙；(d) `LC_MAIN` 入口地址必须命中已登记的函数边界。
3. **`LC_DATA_IN_CODE` 区间防重叠与隐藏代码缝隙检测**：解析 `LC_DATA_IN_CODE` 中每条 8 字节 `data_in_code_entry`（`offset`、`length`、`kind ∈ {1..5}`），校验所有数据岛区间落于 `__TEXT` 内、互不重叠、不覆盖任意 `LC_FUNCTION_STARTS` 声明的函数入口（拦截恶意将真实函数伪装成 `DICE_KIND_DATA` 逃避反汇编的混淆攻击），并扫描 `__TEXT` 内未被任何函数与合法填充覆盖的异常非零/非 NOP 超大隐藏缝隙。

交付头文件、源码、构建配置与单元测试，覆盖合法 ARM64/x86-64 Mach-O 全量验证、超长 ULEB128 溢出与累加回绕、函数入口指向 `__DATA` 或 ARM64 非 4 字节对齐、`LC_DATA_IN_CODE` 恶意遮蔽函数入口以及 `cryptid != 0` 未解密告警等场景。

---

## 实现概览

本仓库已实现上述可嵌入 C++17 静态库，零第三方依赖，并以
`-std=c++17 -Wall -Wextra -Wconversion -Werror`（额外加 `-pedantic` 验证）零告警编译。

目录结构：

- `include/macho_audit/macho_audit.h`：公共接口（`audit` / `audit_file`、
  `Report`、`Finding`、`Options` 及解析后的段/节/函数/数据岛结构）。
- `src/macho_audit.cpp`：审计实现，包含边界安全的小端读取器、严格
  ULEB128 解码器、段/节交叉校验、`LC_MAIN`/加密/函数表/数据岛审计与隐藏缝隙扫描。
- `tests/`：零依赖的内存 Mach-O 构造器与 28 个单元测试（含全部攻击场景）。
- `docs/usage.md`：接口说明、检测项与 finding code 清单。
- `CMakeLists.txt`：静态库 `macho_audit` 与 `macho_audit_tests` 目标，注册 CTest。

构建与测试：

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

在 `xcrun` 不可用的受限环境中，CMake 会自动改用
`/Library/Developer/CommandLineTools/usr/bin/ar` 完成静态库归档。
