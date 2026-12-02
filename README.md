# swf_abc_audit — 零依赖 C++17 SWF/AVM2 ABC 静态审计库

面向静态恶意代码分析宿主的 C++17 检测库：对未压缩 SWF（魔数 `FWS`）以及调用方解压后的 SWF 字节流进行容器结构审计，并对其中 `DoABC`（Tag 82）携带的 AVM2 ABC（ActionScript Bytecode）做完整结构解析与字节码控制流/抽象栈验证。库本身**不执行**任何被扫描字节码，仅做有界解析与抽象解释，无第三方依赖（仅 C++17 标准库）。

## 检测能力与需求对照

| 任务要求 | 实现位置 | 对应测试 |
| --- | --- | --- |
| 8 字节 SWF 头（签名/版本/小端总长）校验 | `src/abc_audit.cpp` `auditSwfImpl` | `testSwfContainerLayer` |
| 位打包 `RECT`（5 位 `Nbits` + 4 个有符号位域 + 字节对齐） | `parseRect` | `testSwfContainerLayer`（`RECT_TRUNCATED`） |
| 短/长 Tag 头（10 位类型 + 6 位长度，长格式 u32 LE）顺序扫描与越界阻断 | `auditSwfImpl` 标签循环 | `testSwfContainerLayer`、CLI `bad_tag_truncated.swf` |
| 定位 `DoABC`（Tag 82），跳过 4 字节 Flags 与 `\0` 名称串 | 同上 | 全部 SWF 级用例、`DOABC_NAME_UNTERMINATED`/`DOABC_FLAGS_TRUNCATED` |
| 1–5 字节严格 LEB128 `u30/u32/s32`，拒绝 6 字节、超宽与非规范编码 | `Reader::readLeb` | `testMalformedSixByteU30`（必备场景 2） |
| 完整 `cpool_info`：int/uint/double/string/Namespace/NS Set/Multiname，1-based 索引、0 保留 | `AbcParser::parseCpool/parseMultiname` | `testMultinameOutOfRange`（必备场景 3） |
| 跨池索引与 QName/RTQName/MultinameL 等引用核验 | `checkRef` + 延迟 TypeName 校验 | 同上、`testLocalAndPoolIndexChecks` |
| `method_info` / `instance_info` / `class_info` / `script_info` / traits | `parseMethods/parseInstancesAndClasses/parseScripts/parseTraits` | 合法用例、`testSuperChainCycle` |
| `super_name` 继承链成环检测 | `AbcParser::detectSuperCycles`（QName 全限定键 + 图遍历） | `testSuperChainCycle`（自环与外部父类对照） |
| `method_body_info`（`max_stack/local_count/init/max_scope_depth/code/exception_info`） | `parseBodies` | 合法用例、`testExceptionTableChecks` |
| 核心 AVM2 指令线性解码与指令边界集合 | `opcodeTable` + `verifyBody` 扫描 | 合法用例（5 条指令精确解码） |
| `s24` 分支目标 = 指令起点 + 偏移，必须命中指令起点 | `resolveTarget`（采用 AVM2 工具链通用约定） | `testBranchIntoInstructionMiddle`（必备场景 4） |
| 异常表 `from < to <= code_len`、`target` 命中边界 | 异常表校验段 | `testExceptionTableChecks`、合法 CFG 用例 |
| 路径敏感抽象操作数栈/作用域高度：不下溢、不超 `max_stack/max_scope_depth` | `verifyBody` worklist + `StackEffect` | `testOperandStackUnderflow`（必备场景 5）、`testLegalControlFlowAndExceptions` |
| `getlocal/setlocal`（含 `getlocal0..3` 快速形式、`hasnext2`、`kill`）局部槽越界 | 指令索引检查段 | `testLocalAndPoolIndexChecks` |
| `coerce`/`callproperty` 等常量池/Multiname 索引非法 | 同上 | `testLocalAndPoolIndexChecks` |
| 纯 C++17 头文件 + 实现 + CMake + 单元测试 | `include/`、`src/`、`CMakeLists.txt`、`tests/` | `ctest` 两个测试 |

五个必备攻击场景均有命名清晰的断言（测试输出含 `[REQUIRED 1/5]` … `[REQUIRED 5/5]` 标记），并同时在库内单元测试与 CLI 二进制夹具两层覆盖。

## 目录结构

```
include/swf_abc/abc_audit.hpp   # 唯一公共头：AuditReport/Finding/Issue/模型与 API、wire 常量
src/abc_audit.cpp               # 全部解析与验证实现（匿名命名空间内的 Reader/AbcParser/verifyBody）
src/main.cpp                    # 命令行扫描器 swf_abc_scan
tests/test_abc_audit.cpp        # 零依赖自研测试框架 + 62 项 CHECK（含五大场景与 lookupswitch）
tests/run_cli_fixtures.sh       # CLI 夹具端到端断言脚本（CTest cli_fixtures）
tests/fixtures/                 # 由 tools/gen_fixtures.js 生成的 11 个真实二进制夹具 + manifest.tsv
tools/gen_fixtures.js           # Node 标准库夹具生成器（python3 在本机为 xcode 桩时使用 node）
CMakeLists.txt                  # 静态库 + CLI + 单元测试 + CTest + install 规则
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Apple Clang / Clang / GCC / MSVC）。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

预期输出：`100% tests passed`，包含 `unit_tests`（62 项断言）与 `cli_fixtures`（11 个二进制夹具）。

也可直接运行：

```sh
./build/test_swf_abc                 # 详细分区输出，失败时退出码非 0
./build/swf_abc_scan sample.swf     # 扫描 SWF；发现问题退出码 1，干净退出 0
./build/swf_abc_scan --abc x.abc    # 直接审计裸 ABC 流
node tools/gen_fixtures.js tests/fixtures   # 重新生成二进制夹具
```

CLI 输出示例（跳转落入指令中部）：

```
bad_branch_middle.swf: 1 finding(s)
  BRANCH_TARGET_NOT_INSTRUCTION_START @swf=46 abc=27 (jump s24 target=5 nearest instruction start=4 (target is +1 bytes in)): s24 branch target does not land on an instruction boundary
```

> macOS 注：在仅预装 Command Line Tools 且未注册 `xcode-select` 的环境中，`/usr/bin/ar`、`/usr/bin/python3` 可能是失效的 xcode 桩。`CMakeLists.txt` 会在检测到 `/Library/Developer/CommandLineTools/usr/bin/ar` 时自动固定归档工具路径；夹具生成请使用随环境提供的 Node（`tools/gen_fixtures.js`）。

## 库 API 用法

```cpp
#include <swf_abc/abc_audit.hpp>
#include <vector>

int main() {
    std::vector<std::uint8_t> swf = /* 读取 FWS 字节流 */;
    swf_abc::AuditOptions options;          // 可选：严格 LEB、路径状态上限等
    swf_abc::AuditReport report = swf_abc::auditSwf(swf, options);

    if (report.clean) {
        // 未发现结构/字节码问题；report.blocks[*].document 含完整解析模型
    }
    for (const swf_abc::Finding& f : report.findings) {
        // f.code 为稳定 UPPER_SNAKE 错误码，f.issue 为枚举，
        // f.swfOffset / f.abcOffset 为定位偏移，f.detail 含索引与边界信息
        std::cerr << swf_abc::formatFinding(f) << '\n';
    }

    // 调用方自行解压 CWS/ZWS 后，对裸 ABC 可直接：
    auto abcReport = swf_abc::auditAbc(abcBytes);
    return report.has(swf_abc::Issue::SuperChainCycle) ? 1 : 0;
}
```

宿主也可使用 `swf_abc::auditSwfFile(path, report)` 直接读文件；`Issue` 枚举与 `issueName()` 提供稳定的机器可读码。解析模型（`AbcDocument`：`cpool`、`methods`、`instances`、`classes`、`scripts`、`bodies` 及其 `instructions/exceptions`）通过 `AuditReport::blocks` 暴露，便于二次分析。

## 实现要点与防御设计

- **严格变长整数**：LEB128 最多读 5 字节；第 5 字节仍带续位即 `LEB128_TOO_MANY_BYTES`；`u30` 校验 30 位宽度、`u32/s32` 校验 32 位；多字节编码末组载荷为 0 判为非规范冗余（`LEB128_NON_CANONICAL`）。`s32` 按 ABC 约定以 u32 位模式解释为二补码。
- **索引语义区分**：常量池（字符串/整数/Namespace/NS Set/Multiname）为 1-based、`0` 为隐式保留；`method/class/script/body` 中的结构引用为 0-based。指令中的池索引按 1-based 严格校验（`0` 即非法）。
- **分支目标约定**：`target = instruction_offset + sign_extend(s24)`，与 RABCDAsm/JPEXS 等工具及运行时约定一致；`lookupswitch` 的 default + case 偏移同样逐条校验。
- **抽象解释**：对每条路径维护 `(指令偏移, 操作数栈高, 作用域深)`，worklist + 状态去重，带 `maxPathStatesPerBody` 上限；按 Multiname 形态计入 RTQName/MultinameL 等晚绑定名字/命名空间的额外栈槽；下溢路径不再传播高度以避免级联噪声。
- **全路径有界**：所有读取经 `Reader` 边界检查；攻击者可控计数受 `maxPoolEntries/maxTags` 限制；任何截断/未知 kind/非法 opcode 都产生确定 `Issue` 并安全中止当前 ABC 块，不发生越界读或分配爆炸。
- **多 DoABC**：一个 SWF 中所有 Tag 82 都会被审计， finding 带 `tagIndex` 与绝对 `swfOffset`。

## 许可证

示例/测试代码随任务交付；库为零依赖标准 C++17，可直接嵌入静态分析宿主。

---

## 附：原始任务说明

历史多媒体归档扫描器在静态检测遗留 `.swf` 样本时，需要阻断针对 ActionScript 虚拟机（AVM2）ABC（ActionScript Bytecode）解析器的内存破坏与类型混淆攻击。攻击者常在 `DoABC` 标签中构造超长变长整型 `u30`、越界指向常量池的 Multiname、自环类继承链，或在方法字节码中埋藏指向指令中部的 24 位有符号跳转与操作数栈下溢序列，使运行时解释器错把整数当作对象指针解引用。

为静态恶意代码分析宿主开发零外部依赖的 C++17 检测库，对未压缩 SWF（魔数 `FWS`）及调用方解压后的 SWF 字节流执行深度结构与字节码审计。首先校验 8 字节头（签名、版本、小端文件总长）与位打包 `RECT` 结构（5 位 `Nbits` 引导 4 个有符号位域并按字节对齐补齐），顺序扫描短/长 Tag 头（10 位类型与 6 位长度，长格式接 32 位小端长度），定位 `DoABC`（Tag 82，跳过 4 字节 Flags 与 `\0` 终止名称串）并阻断 Tag 越界或截断。在 ABC 段内严格实现 1 至 5 字节 LEB128 变长整型 `u30`/`u32`/`s32` 解码（拒绝超 5 字节编码与高位非规范截断），完整解析 `cpool_info` 常量池（整数、无符号整数、双精度、字符串、Namespace、NS Set 与 Multiname 均采用 1-based 索引，0 为隐式保留），核验所有跨池索引与 QName/RTQName/MultinameL 引用合法。随后解析 `method_info`、`instance_info`（检测 `super_name` 继承链成环）及 `method_body_info`（`max_stack`、`local_count`、`max_scope_depth`、`code` 与 `exception_info`），对核心 AVM2 指令流执行控制流边界与抽象栈/作用域深度验证：解码 `s24` 相对分支目标确保精确命中合法指令起点、校验异常表 `from < to <= code_len` 且 `target` 落在指令边界、模拟每条路径的操作数栈与作用域栈高度不发生负值下溢或突破声明上限，并拦截 `getlocal`/`setlocal`/`coerce`/`callproperty` 访问越界局部槽位或非法常量池索引。提供纯 C++17 头文件、实现源码、CMake 配置及覆盖合法 ABC 方法体、畸形 6 字节 `u30`、Multiname 越界、跳转落入指令中部与操作数栈下溢的单元测试。
