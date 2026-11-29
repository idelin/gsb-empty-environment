# mpk_audit

可嵌入内存管理器的 **header-only、零第三方依赖** C++17 核验库，用于对 x86-64
Intel MPK/PKU 页表保护域配置与沙箱代码段的 PKRU 绕过风险执行静态隔离核验。
在 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（另含 `-Wpedantic`）下零告警编译。

## 模块结构

| 头文件 | 职责 |
| --- | --- |
| `include/mpk_audit/types.hpp` | 基础类型、PTE/PKEY 位常量、小端序解码、地址区间 |
| `include/mpk_audit/page_table.hpp` | PTE/PKRU 解析、4/5 级页表遍历、有效读/写/执行权限计算 |
| `include/mpk_audit/sparse_memory.hpp` | 稀疏 4KiB 物理内存模型与页表构造器（`IPageTableReader` 实现） |
| `include/mpk_audit/scanner.hpp` | 逐字节机器码扫描：WRPKRU / XRSTOR / XRSTORS，含前缀与跨页 |
| `include/mpk_audit/policy.hpp` | 多安全域策略、密钥区 PKEY、受控切换门白名单 |
| `include/mpk_audit/virtual_memory.hpp` | 经页表解析的虚拟地址字节源（`IByteSource` 实现） |
| `include/mpk_audit/audit.hpp` | W^X、密钥页 PKEY、内核页误用、非法写 PKRU、切换门恢复审计 |
| `include/mpk_audit/mpk_audit.hpp` | 单一聚合入口，`#include` 即可 |

嵌入方可实现 `IPageTableReader` / `IByteSource` 两个抽象接口，直接对接自有快照，
而不必依赖内置的稀疏内存模型。

## 架构语义

- PTE 按小端序解码：P(0)、R/W(1)、U/S(2)、PS(7)、PKEY(62:59，16 个域 0–15)、NX(63)。
- PKRU 域 k：`AD_k = bit 2k`（禁止读写）、`WD_k = bit 2k+1`（禁止写）。
- 遍历沿全路径累积权限：任一中间项 `R/W=0` 即只读，`NX=1` 沿路径向下传播，
  `U/S=0` 使整页降级为监督页。
- **PKRU 仅约束用户态数据读/写，不约束指令提取**；执行由 `U/S` 与 `NX` 决定
  （用户态取指要求 `U=1 且 NX=0`，内核态取指只看 `NX`）。
- 监督页（`U=0`）不被用户态 PKRU 隔离，因此对其设置非默认 PKEY 属于配置缺陷。

## 扫描器

- 对每个字节偏移都作为候选起点，可检出隐藏在立即数/位移中以及相互重叠的编码。
- WRPKRU `0F 01 EF`；XRSTOR `0F AE /5`；XRSTORS `0F C7 /3`（按 ModRM 的 reg 字段判定）。
- 回溯识别合法前缀串：若干 legacy 前缀 + 至多一个紧接操作码的 REX 前缀。
- `scanVirtual` 经 `IByteSource` 逐字节读取，未映射字节作为间隙断开，因此
  **跨 4KiB 页边界拆分** 的序列在相邻页连续映射时仍可命中。
- 落在切换门白名单区间内的命中标记为 `inside_gate`，其余作为非法写 PKRU 上报。

## 审计项（`FindingType`）

- `kWxorViolation`：沙箱可执行页（`U=1 && NX=0`）同时可写。
- `kKeyPageDefaultPkey`：敏感密钥区页面落入默认 `PKEY=0`。
- `kKernelPkeyMisuse`：内核页（`U=0`）携带非默认 PKEY，误用用户态 PKRU 假设。
- `kIllegalPkeyWrite`：白名单切换门之外出现 WRPKRU/XRSTOR/XRSTORS。
- `kGateNotRestored`：切换门出口 PKRU 未恢复，特权域仍 `AD=0 WD=0`。
- `kGateUnpairedSwitch`：门内 WRPKRU 计数为奇数（缺配对恢复）的启发式告警。

## 构建与测试

自包含单元测试（33 个用例）覆盖合法 PKEY+PKRU 访问判定、立即数/跨页隐藏的
`0F 01 EF`、XRSTOR/XRSTORS 拦截、W^X 违规、密钥页落入 PKEY=0、切换门泄漏等攻防场景。

```sh
make test            # 直接用 clang++/g++，严格告警并运行测试
# 或
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

库本身为 INTERFACE 目标 `mpk_audit`，仅暴露 `include/`，不产生任何第三方依赖。
