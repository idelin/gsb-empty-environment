# spirv_audit — 可嵌入的 SPIR-V 静态准入检测库

面向图形驱动 / WebGPU 后端的**驱动准入宿主**：在把不受信任的 SPIR-V
二进制交给真正的编译器或后端之前，用 C++17 纯标准库做一次 fail-closed
静态审计，拦截可诱发编译器栈溢出、越界访问与结构化控制流破坏的恶意
字节码。库本身的所有图遍历 / CFG 遍历均为**迭代且有界**，不会被循环
类型图或畸形流反过来打穿宿主栈。

## 检测能力

| 阶段 | 校验内容 | 主要 `IssueCode` |
| --- | --- | --- |
| 输入/头 | 空输入、4 字节对齐、头部 5 字长度、魔数（含大端归一）、版本策略（默认接受 1.0–1.6）、schema、bound 非零与上界（默认 `1<<20`） | `InputEmpty` `InputLengthNotWordAligned` `StreamTooShortForHeader` `BadMagic` `UnsupportedVersion` `BadSchema` `BoundInvalid` `BoundTooLarge` |
| 指令帧 | `wordCount==0`、`wordCount` 跨越流尾的截断指令 | `WordCountZero` `InstructionTruncated` |
| ID 与段 | ID 非 0、Result ID / 操作数 ID  `< bound`、Result ID 重复、引用未定义 ID、逻辑段顺序（Cap→Ext→ExtInstImport→MemoryModel→EntryPoint→ExecutionMode→Annotation→Type/Const/Global→Function） | `IdZero` `ResultIdOutOfBound` `OperandIdOutOfBound` `DuplicateResultId` `UndefinedIdReference` `SectionOrderViolation` |
| 类型图 | 构建 `OpTypeStruct` 成员边与 `OpTypePointer` pointee 边，迭代三色 DFS 阻断递归类型环（自环、struct↔pointer、多节点环） | `RecursiveTypeCycle` |
| 控制流 | `OpSelectionMerge`/`OpLoopMerge` 目标必须是同函数 `OpLabel`、不能指向自身、merge 必须紧邻终结符、块必须有终结符；Loop continue 目标有效性与回 header 闭合；CFG 可达性 BFS；无 `OpLoopMerge` 头的回边、死块中的回边、跨函数分支 | `MergeTargetNotLabel` `MergeTargetWrongFunction` `MergeTargetSelf` `MergePlacementInvalid` `MergeConflict` `LoopContinueInvalid` `LoopContinueNotClosing` `BlockMissingTerminator` `LabelOutsideFunction` `BranchTargetWrongFunction` `UnreachableBlock` `IllegalBackEdge` `UnreachableBackEdge` |
| AccessChain | 解析 base 指针→pointee 类型，按索引步进；常量索引对 `OpTypeStruct`（成员数）、`OpTypeArray`（常量长度）、`OpTypeVector`/`OpTypeMatrix`（分量/列数）做越界判定；struct 索引必须为常量；动态索引与 RuntimeArray 不臆断 | `AccessChainBadBase` `AccessChainTypeError` `AccessChainIndexOutOfBounds` `StructIndexNotConstant` |

> 这是准入策略层的静态检测器，不是完整 SPIR-V 规范验证器（不替代
> SPIRV-Tools `spirv-val` 或驱动内建校验）。对递归类型图、不可达块、
> 无循环合并指令的回边等采取保守拒绝策略，适合“先拦一道”的宿主场景。

## 目录结构

```
include/spirv_audit/spirv_audit.hpp   公共 API（唯一需要包含的头）
src/spirv_audit.cpp                    全部实现（单翻译单元，可直接并入宿主目标）
src/cli.cpp                            命令行准入工具
tests/spv_builder.hpp                  零依赖 SPIR-V 字流构造器（测试/夹具共用）
tests/spv_scenarios.hpp               规范着色器与各类畸形字节码场景
tests/test_spirv_audit.cpp             单元测试（自带断言框架，无第三方依赖）
tests/cli_smoke.sh                     CLI + 夹具端到端冒烟
tools/gen_fixtures.cpp                 生成规范/畸形 .spv 夹具语料
CMakeLists.txt                         静态库 / CLI / 测试 / 夹具 / CTest
build.sh                               一键 configure + build + ctest
```

## 构建与测试

要求 C++17 编译器（已在 Apple clang 21 / CMake 4.2 验证），无任何第三方
依赖、无需联网。

```sh
# 一键：配置、构建、运行全部 CTest（macOS 受限镜像下会自动优先使用
# /Library/Developer/CommandLineTools 下的真实 ar/ranlib）
./build.sh

# 或手动
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以不使用 CMake 直接编译测试：

```sh
clang++ -std=c++17 -O2 -Wall -Wextra -Iinclude -Itests \
    tests/test_spirv_audit.cpp src/spirv_audit.cpp -o spirv_audit_tests
./spirv_audit_tests
```

当前测试包含 9 个用例组、194 项断言，覆盖：最小规范模块、富规范着色器
（EntryPoint + struct/array/vector AccessChain + 结构化 if/loop）、魔数/
版本/bound/schema/对齐、`wordCount=0` 与各类截断、超界/重复/未定义 ID、
段顺序、三类递归类型环与 1500 节点大环、merge 目标/位置/跨函数/自指、
非法回边/不可达块/不可达回边、AccessChain 三类聚合越界与非常量 struct
索引、文件审计，以及 128 组确定性随机/全零/全 `0xFF` 输入的不崩溃模糊
测试。测试二进制还可使用 `-fsanitize=address,undefined` 构建，已验证
无内存/UB 诊断。

## 命令行用法

```sh
build/spirv_audit_cli path/to/shader.spv            # 打印报告；ADMIT 退出 0，REJECT 退出 1
build/spirv_audit_cli --max-bound 1048576 shader.spv
build/spv_fixture_gen build/fixtures                # 生成全套夹具
build/spirv_audit_cli build/fixtures/valid_canonical.spv
```

## 嵌入 API

```cpp
#include "spirv_audit/spirv_audit.hpp"

spirv_audit::AuditOptions options;   // 可选：max_id_bound / max_issues / 版本范围

// 三种入口：原始字节、word 数组、文件
spirv_audit::Report report = spirv_audit::audit_bytes(data, size, options);
// spirv_audit::Report report = spirv_audit::audit_words(words, count, options);
// spirv_audit::Report report = spirv_audit::audit_file("/path/to/shader.spv", options);

if (!report.accepted) {
    for (const spirv_audit::Issue& issue : report.issues) {
        // issue.code / word_offset / instruction_index / opcode / detail
        std::cerr << spirv_audit::issue_code_name(issue.code) << ": "
                  << issue.detail << "\n";
    }
    // 拒绝加载该着色器
}
```

- 单次审计无跨调用可变状态（opcode 表为静态只读），可在多线程宿主中
  并发调用。
- 公共入口在边界捕获异常并转换为 `InternalError` 报告，不会把异常
  泄漏进驱动加载路径。
- `audit_bytes` 按小端组装字；遇到字节交换魔数 `0x03022307` 时自动整体
  归一化，因此大端写出的 SPIR-V 也能正确审计。

## 安全实现要点

- **有界遍历**：指令解析完全由 `wordCount` 与流长度约束；类型环检测用
  显式栈三色 DFS；CFG 用 BFS；AccessChain 每消费一个索引前进一步，步数
  不超过指令字数。检测器自身不存在随不可信图深度增长的调用栈。
- **先限额后分配**：header `bound` 超过策略上限时直接 `BoundTooLarge`
  返回，不会按恶意 bound 分配大型 ID 索引数组。
- **边界检查**：所有指令字访问都对照 `wordCount`；字符串操作数通过
  NUL 字节与 4 字节填充定位，畸形字符串不会越界。
- **诊断可定位**：每个 `Issue` 携带流字偏移、指令序号、opcode 助记符
  与包含具体 ID / 上下界的说明，便于宿主日志与灰度拦截策略。
