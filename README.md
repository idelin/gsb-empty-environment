# pcapng-audit

面向网络入侵取证/DPI 前置链路的 PCAPNG 容器安全审计静态库。库只检查原始区块流，不解码链路层或应用层报文，无第三方依赖，要求 C++17。

## 审计能力

- 文件首块必须是 Section Header Block（`0x0A0D0D0A`），并通过 Byte-Order Magic（`0x1A2B3C4D`）识别每个 Section 的小端或大端编码；未知魔数、非 `1.0` 版本均拒绝。
- 支持多 Section 串联和合法字节序切换。每个 SHB 建立独立的 Interface ID 空间，IDB 从 0 顺序编号；新 Section 不会继承旧 Section 的接口。
- 所有区块执行通用边界校验：`Block Total Length >= 12`、4 字节对齐、不越过文件末尾，且尾部 `Block Total Length` 与头部完全一致。
- SHB、IDB、EPB、ISB、NRB 的 Options 按 TLV 严格解析。选项值、4 字节填充均不得越过区块体；存在选项时必须有无重复的 `opt_endofopt`（`0, 0`），其长度必须为 0，且终止符后不得有任何残留字节。
- NRB 先按 `record type 0 / record length 0` 结束记录区，再解析 Options，防止把记录区与选项区做歧义解释。
- IDB 的 `SnapLen` 用于约束 EPB：`Captured Packet Length <= Original Packet Length`，且非零 `SnapLen` 下 `Captured <= SnapLen`；包数据及对齐填充不得越过区块体。
- EPB 的 `Interface ID` 必须指向当前 Section 已声明的 IDB；ISB 的接口引用也做同样检查。
- 按 Section 和接口分别跟踪 EPB 时间戳。发生回退时产生 Warning，便于告警/人工研判，但不会单独阻断格式合法的抓包。
- 未知区块类型在完成通用边界和双长度校验后产生 Warning 并跳过，便于兼容厂商扩展；所有 Error 均应阻止文件进入 DPI。

### Section Length 口径

`Section Length` 按 PCAPNG 规范定义为 SHB 自身之后的字节数，直到下一个 SHB 或 EOF。除 `0xFFFFFFFFFFFFFFFF`（-1）外，该值必须与解析器实际走到的内容长度精确相等。

SHB 的 `Block Total Length` 本身不计入该字段。

## 公共接口

```cpp
#include "pcapng/audit.hpp"

std::vector<std::uint8_t> bytes = load_untrusted_capture();
const pcapng_audit::AuditResult report =
    pcapng_audit::audit_pcapng(bytes);

if (!report.ok()) {
  for (const auto& diagnostic : report.diagnostics) {
    if (diagnostic.severity == pcapng_audit::Severity::Error) {
      reject_to_dpi(diagnostic.code, diagnostic.offset,
                    diagnostic.message);
    }
  }
}

// ok(): 没有 Error；Warning 仍返回 true。
// clean(): 没有任何 Error 或 Warning。
```

主要输出：

- `diagnostics`：错误码、严重级别、绝对文件偏移、区块索引、Section 索引和说明。
- `sections`：Section 大小端、版本、声明/实际长度、SHB 偏移、IDB 数量、区块数量。
- `interfaces`：Section 内接口 ID、LinkType、SnapLen 及来源区块。
- `blocks`、`options`：已通过边界校验的区块与选项元数据。
- `packets`：EPB 的接口、64 位时间戳、捕获长度和原始长度。

所有索引均从 0 开始；偏移为输入缓冲区的绝对字节偏移。解析函数无全局可变状态，可用于并发审计。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

静态库目标为 `pcapng_audit`，CMake 别名 `pcapng::audit`；安装时复制 `include/` 与 `libpcapng_audit.a`。库和测试均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

测试覆盖：

- 小端/大端混合、多 Section、合法字节序切换和 Section 内 ID 重置；
- 头尾 `Block Total Length` 不一致；
- `Section Length` 与实际内容失配；
- 跨 Section 的 EPB 越界 `Interface ID`；
- `Captured > Original`、`Captured > SnapLen`、包数据溢出；
- Options 长度越界、缺少 `opt_endofopt`、非零终止长度、终止后隐藏字节；
- 时间戳回退 Warning、首块非 SHB、未知 Byte-Order Magic、不支持版本；
- 512 组确定性字节变异输入的有界性回归。

## 目录

```text
include/pcapng/audit.hpp   公共接口与审计结果模型
src/audit.cpp              区块、字节序、Options 和语义审计实现
tests/audit_tests.cpp      自包含攻防样本与 CTest 入口
CMakeLists.txt             静态库、严格告警、测试与安装配置
```
