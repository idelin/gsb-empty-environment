# eBPF/XDP 静态核验库

面向云原生边缘防火墙准入服务的 C++17 静态核验库。库直接读取原始
`struct bpf_insn` 指令数组，不依赖 libbpf、内核头文件或第三方库，默认采用
失败关闭（fail-closed）策略。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试均以以下选项编译：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

构建产物为 `libebpf_xdp_verifier.a`。`cmake --install build --prefix ...`
会安装静态库、公开头文件和 CMake 导出目标 `ebpf::xdp_verifier`。

## 公开接口

主头文件为 `include/ebpf/xdp_verifier.hpp`，另提供
`include/ebpf_verifier.hpp` 与 `include/xdp_verifier.hpp` 两个转发头。

```cpp
#include <ebpf/xdp_verifier.hpp>

ebpf::xdp::Result result =
    ebpf::xdp::verify(instructions.data(), instructions.size());

if (!result) {
    for (const ebpf::xdp::Issue& issue : result.issues) {
        // issue.code, issue.pc, issue.message
    }
}
```

`Result::ok` 仅在整条指令流通过全部检查时为 `true`。也可使用有状态入口：

```cpp
ebpf::xdp::Options options;
options.max_packet_offset = 65535;
options.max_issues = 32;
ebpf::xdp::XdpVerifier verifier(options);
ebpf::xdp::Result result = verifier.verify(instructions);
```

公开的 `bpf_insn` 与 64 位 eBPF 指令 ABI 一致（8 字节）。`ErrorCode`
区分非法跳转、CFG 环、未初始化值、栈越界/未对齐、上下文写入、报文越界、
指针算术溢出、JMP32 指针截断、辅助函数生成失效等拒绝原因。

## 核验模型

- 解析 ALU32/ALU64、LDX、ST/STX、JMP/JMP32、CALL、EXIT 和
  `LD_IMM64`；其他类别、原子操作、伪调用和 map 伪加载按不支持拒绝。
- 建立可达指令 CFG，拒绝越界目标、落入 `LD_IMM64` 第二槽的目标以及环。
- 寄存器状态区分 `SCALAR`、`CTX`、`PKT_PTR`、`PKT_END`、`FP` 和未初始化/
  不可合并状态；控制流汇合时对安全范围取交集，对类型分歧保守降级。
- XDP 上下文只允许对齐的 32 位读取。偏移 `0`/`4` 分别产生当前报文代的
  `PKT_PTR`/`PKT_END`，其余合法 `xdp_md` 字段产生标量；任何上下文写入直接拒绝。
- 报文访问要求基址为当前代的 `PKT_PTR`，并满足已经过证明的排他上界。
  对 `PKT_PTR + delta <= PKT_END`（以及 `>`、`<`、`>=` 的等价取反分支）
  采用 64 位无符号比较推导范围；JMP32、带符号指针比较和跨代比较均拒绝。
- 可变标量偏移同时携带静态偏移、动态范围和不透明动态令牌。只有当同一
  动态偏移表达式完成无符号边界检查后，才允许相应宽度的报文访问。
- 指针算术只允许 64 位常量或已知非负、非溢出且不超过
  `MAX_PACKET_OFF` 的标量范围。负偏移、未知范围、64 位溢出和越过上限均拒绝。
- 栈访问必须是 `FP + off`，且完整区间落在 `[-512, 0)`、按访问宽度对齐、
  读取字节已初始化。指针溢出到栈只允许完整 64 位存储。
- `bpf_xdp_adjust_head`（44）和 `bpf_xdp_adjust_tail`（45）会使当前报文代失效：
  旧 `PKT_PTR`、旧 `PKT_END` 及栈中的报文指针不可再用；重新从上下文读取后
  产生新报文代。其他辅助函数不在准入白名单内。

## 测试覆盖

`tests/xdp_verifier_tests.cpp` 覆盖：

- 合法的 Ethernet + IPv4 + TCP XDP 过滤器，以及多层逐步边界检查；
- 缺少边界检查的报文越界读；
- `JMP32` 对 64 位报文指针的截断比较；
- `adjust_head` 后复用旧报文指针或旧 `PKT_END`，以及重新读取后的合法访问；
- 栈越界、未对齐、未初始化读取；
- 负偏移、未知可变偏移、超过 `MAX_PACKET_OFF` 和算术溢出绕过；
- 对 `xdp_md` 只读上下文的写入；
- CFG 回边、越界跳转和未初始化寄存器读取；
- 已校验可变标量报文偏移的合法访问。

## 使用限制

该库是面向 XDP 数据面白名单策略的静态核验器，不执行 JIT，也不替代内核
verifier。map、BPF-to-BPF 调用、原子指令、任意辅助函数和报文指针差值运算
当前均明确拒绝，避免在未建模能力上产生误放行。
