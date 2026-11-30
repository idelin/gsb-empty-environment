# cetverify

零外部依赖的 C++17 静态库，供高安全发行版构建管线与运行时加载门禁在装载
ELF64（x86-64）可执行文件/共享库前，直接对原始字节流做 Intel CET
（IBT + SHSTK）控制流完整性核验。按
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译。

## 公共接口

全部接口位于命名空间 `cet`，统一头文件入口 `cetverify/cetverify.hpp`。

- `parseElf64(const std::vector<unsigned char>&)`：严格解析 ELF64，
  任何结构非法（魔数、类别、字节序、表头越界、长度回绕等）抛出
  `cet::ParseError`，返回拥有字节副本的 `cet::Elf64Image`。
- `verifyCetImage(const Elf64Image&, const VerifyOptions&)`：执行 CET
  策略核验，返回 `VerifyResult`；`ok()` 为真表示未发现任何问题，
  否则 `issues` 给出机器可读的 `IssueCode`、地址与人类可读说明。
- `VerifyOptions::indirectTargets`：加载器已知的额外间接调用目标地址集合
  （函数入口、PLT 项、虚表项等），库内还会自动并入符号表、`.plt` 与
  `R_X86_64_RELATIVE`/`R_X86_64_IRELATIVE` 重定位推导出的目标。
- `decodeInstruction(...)`：独立可用的 x86-64 线性解码子集，输出指令长度
  及 `endbr64`/`notrack_indirect`/`rstor_ssp`/`wrss`/`wruss` 标记。

## 核验内容

- ELF64 头、Program Header（`PT_LOAD`/`PT_NOTE`/`PT_DYNAMIC`/
  `PT_GNU_RELRO`）与 Section Header 的边界和回绕检查。
  `PT_NOTE` / `.note.gnu.property` 链表按 8 字节对齐严格解析，
  要求同时声明 `GNU_PROPERTY_X86_FEATURE_1_IBT` 与
  `GNU_PROPERTY_X86_FEATURE_1_SHSTK`；截断、长度回绕、未对齐或缺标志
  分别报告独立问题码。
- 对每个间接目标，要求其落在 `PF_X` 段内、是线性扫描得到的指令边界
  （杜绝指令中段伪造的 `ENDBR64` gadget），且首 4 字节精确为
  `F3 0F 1E FA`。
- 线性扫描可执行段，识别裸 `NOTRACK`（`3E` 紧邻间接 `CALL`/`JMP`）、
  越权的 `WRSSQ`/`WRUSSQ`/`RSTORSSP`，以及 `PF_W | PF_X` 的 W+X 段。

## 解码器子集边界

覆盖常见遗留前缀（REX、`66`、`67`、`F2`、`F3`、段前缀、`LOCK`）、
`0F`/`0F 38`/`0F 3A` 转义、ModRM/SIB、1/2/4 字节位移与立即数，
足以确定常规编译器生成代码的指令边界。VEX（`C5`/`C4`）、EVEX（`62`）
与 3DNow! 明确返回 `UnsupportedEncoding`，核验器据此报告 `DecodeFailure`
而非给出可能错误的边界，符合加载门禁的失效关闭（fail-closed）原则。

## 构建与测试

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

产物为静态库 `libcetverify.a` 与测试可执行文件 `cetverify_tests`。
测试镜像由 `tests/elf_builder.cpp` 在内存中合成，无需外部 `objcopy`/
`ld` 工具，覆盖合规镜像、缺 SHSTK/IBT、截断与回绕 note、note 未对齐、
指令中段 `ENDBR64` gadget、`NOTRACK`、`WRSSQ`/`WRUSSQ`/`RSTORSSP`、
W+X 段及非执行目标等场景。
