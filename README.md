# nftguard

`nftguard` 是一个可嵌入的 C++17 静态库，用于在 `nf_tables` 二进制规则集下发
内核前执行静态安全核验。库只依赖 C++17 标准库，不依赖 libnftnl、内核头文件或
第三方解析器。

它覆盖四类关键风险：

- 畸形 `nlattr`：短头、越界、长度溢出、非零对齐填充和嵌套容器逃逸。
- 寄存器安全：旧/新寄存器映射、越界写入、裁决寄存器类型隔离和未初始化读取。
- 控制流安全：同表目标校验、禁止跳转 Base Chain、环路检测和 `NFT_JUMP` 深度。
- 策略完整性：安全基线模式下检测短路后不可达的 `NFT_DROP`。

## 构建

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库和测试均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（Apple Clang
额外启用 `-pedantic`）。产物为 `libnftguard.a`，安装规则会安装
`include/nftguard/nftguard.h`。

## 公共 API

```cpp
#include "nftguard/nftguard.h"

nftguard::ByteView view(bytes.data(), bytes.size());

nftguard::ValidationReport report = nftguard::validate(view);
for (const nftguard::Diagnostic& diagnostic : report.diagnostics) {
    std::cerr << nftguard::to_string(diagnostic.code) << ": "
              << diagnostic.message << '\n';
}
```

- `decode(ByteView)` 只解码并返回 `DecodeResult`。
- `validate(ByteView, Policy)` 解码后执行全部静态检查。
- `validate(const Ruleset&, Policy)` 可直接检查调用方构造的 `Ruleset`。
- `ByteView` 不持有缓冲区，输入必须在调用期间保持有效。
- `DecodeResult::ok()` 和 `ValidationReport::ok()` 在没有任何诊断时返回真。

所有诊断均为错误级。`Diagnostic` 携带稳定的 `DiagnosticCode`、文本消息、
绝对字节偏移、表/链名，以及可选的规则和表达式下标。

## 二进制封装

所有 TLV 头和数据中的整数均按小端解析。根输入是连续的根级嵌套属性：

| 根级类型 | 值 | 内容 |
| --- | ---: | --- |
| `NFTA_MESSAGE_TABLE` | 1 | `nft_table` 属性集合 |
| `NFTA_MESSAGE_CHAIN` | 2 | `nft_chain` 属性集合 |
| `NFTA_MESSAGE_RULE` | 3 | `nft_rule` 属性集合 |

每条 `nlattr` 使用标准布局：

```text
offset  size  field
0       2     nla_len，包含 4 字节头
2       2     nla_type，最高位可带 NLA_F_NESTED
4       ...   payload
```

解析器强制 `nla_len >= 4`、完整属性及对齐填充不越过父容器、所有填充字节为零，
并拒绝超出 32 位 Netlink 长度域或未消费的尾部碎片。

表属性支持 `NAME`、`FLAGS`、`HANDLE`、`USE`、`PAD`、`USERDATA`、`OWNER`。
链属性支持 `TABLE`、`NAME`、`HOOK`、`POLICY`、`FLAGS` 以及常见元数据属性；
存在合法 `NFTA_CHAIN_HOOK` 的链被视为 Base Chain。规则属性支持 `TABLE`、
`CHAIN`、`HANDLE`、`EXPRESSIONS`，表达式列表元素类型为 `NFTA_LIST_ELEM`，
每个元素包含 `NFTA_EXPR_NAME` 和嵌套的 `NFTA_EXPR_DATA`。

支持并严格解码以下表达式：

| 表达式 | 必需数据属性 |
| --- | --- |
| `payload` | `DREG`、`BASE`、`OFFSET`、`LEN` |
| `meta` | `KEY`、`DREG` |
| `immediate` | `DREG`、`DATA`（值或裁决） |
| `cmp` | `SREG`、`OP`、`DATA`（值） |
| `bitwise` | `SREG`、`DREG`、`LEN`、`MASK`、`XOR` |
| `lookup` | `SET`、`SREG`、`DREG` |
| `byteorder` | `SREG`、`DREG`、`OP`、`LEN`、`SIZE` |
| `counter` | 无必需属性；可选 `BYTES`、`PACKETS` |

表达式数据属性（`NFTA_IMMEDIATE_DATA`、`NFTA_CMP_DATA`、
`NFTA_BITWISE_MASK`、`NFTA_BITWISE_XOR`）本身就是嵌套容器，容器内必须恰好有
一个 `NFTA_DATA_VALUE` 或允许时的 `NFTA_DATA_VERDICT`。裁决属性内使用
`NFTA_VERDICT_CODE` 和可选的 `NFTA_VERDICT_CHAIN`；`JUMP`/`GOTO`
必须给出目标链，其他裁决不得携带目标链。

`NFTA_BITWISE_SIZE` 是库扩展属性，缺省为 1，用于强制
`LEN % SIZE == 0`。`byteorder` 的 `SIZE` 必须为 2、4 或 8。
`NFTA_LOOKUP_LEN` 是查询键长度扩展，缺省为 4。

标准 lookup 规则本身不含集合内 verdict 映射。若调用方能够提供静态映射，
可将一个 `nft_data` 裁决放入 `NFTA_LOOKUP_VERDICT` 扩展属性；该裁决会参与
CFG 目标校验、环路检测和深度计算。

## 寄存器模型

寄存器文件大小为 64 字节：

- `NFT_REG_1..4` 各占 16 字节，对应槽 0..15。
- `NFT_REG32_00..15` 编号 8..23，各占 4 字节，按编号顺序覆盖同一 64 字节。
- `NFT_REG_VERDICT` 编号 0，与通用数据寄存器文件隔离。

每个 32 位槽维护 4 位字节初始化掩码。部分写入不会被误认为完整初始化；任何读
取只要覆盖到未初始化字节就产生 `UNINITIALIZED_REGISTER`。每条规则从空白寄存器
状态开始，按表达式顺序传播。

## 策略与 CFG

```cpp
struct Policy {
    std::uint32_t max_header_read_size = 512;
    std::size_t max_jump_depth = NFT_JUMP_STACK_SIZE; // 16
    bool audit_unreachable_drop = true;
};
```

`payload` 的 `offset + len` 必须不大于 `max_header_read_size`。所有
`JUMP`/`GOTO` 目标必须存在于同一表中且不能是 Base Chain。CFG 使用迭代式三色
DFS 检测任意直接、间接及 `JUMP`/`GOTO` 混合环路；无环时计算任意路径上最多的
`NFT_JUMP` 边数，17 层嵌套会触发 `JUMP_STACK_OVERFLOW`。

安全基线审计从每条链首规则开始传播可达性。可达的无条件 `NFT_ACCEPT`、
`NFT_DROP` 或 `NFT_GOTO` 会终止当前链后续执行；之后出现的无条件
`NFT_DROP` 产生 `UNREACHABLE_DROP`。`NFT_JUMP` 会返回，不短路后续表达式。

## 诊断码

`INVALID_NLATTR`、`NLATTR_OVERFLOW`、`NLATTR_OUT_OF_BOUNDS`、
`NLATTR_PADDING_NONZERO`、`MISSING_ATTRIBUTE`、`DUPLICATE_ATTRIBUTE`、
`UNKNOWN_ATTRIBUTE`、`INVALID_ATTRIBUTE_LENGTH`、
`INVALID_ATTRIBUTE_VALUE`、`UNKNOWN_EXPRESSION`、`PAYLOAD_OUT_OF_BOUNDS`、
`REG_OUT_OF_BOUNDS`、`VERDICT_REG_STORE`、`VERDICT_REG_LOAD`、
`REG_TYPE_MISMATCH`、`UNINITIALIZED_REGISTER`、`LENGTH_ALIGNMENT`、
`INVALID_VERDICT`、`UNKNOWN_CHAIN`、`JUMP_TO_BASE_CHAIN`、`JUMP_CYCLE`、
`JUMP_STACK_OVERFLOW`、`UNREACHABLE_DROP`、`DUPLICATE_TABLE`、
`DUPLICATE_CHAIN`。

## 测试覆盖

`tests/test_nftguard.cpp` 直接构造小端二进制 TLV，覆盖：

- 合法多链表、链、规则：`payload` + `bitwise` + `cmp` + `NFT_JUMP` 到合规子链。
- `meta`、`byteorder`、`lookup`、`counter` 解码和合法数据流。
- `NFT_REG32_15` 写 8 字节、`NFT_REG_4` 写 17 字节。
- 未初始化寄存器被 `cmp` 读取。
- 普通数据写入 `NFT_REG_VERDICT`，以及从裁决寄存器读取普通数据。
- 三条链 `JUMP`/`GOTO` 混合环路，以及 lookup 映射裁决环路。
- 17 层 `NFT_JUMP` 超限、非法跳转 Base Chain、未知目标链。
- 无条件 `NFT_ACCEPT` 后不可达 `NFT_DROP`。
- 短 `nla_len`、越界属性、非零填充、payload 边界、长度对齐。
