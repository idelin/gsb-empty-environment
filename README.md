# nft_preflight

`nft_preflight` 是一个可嵌入网络控制面的 C++17 `nftables` Netlink 预检库。
它在规则批处理提交内核前，对 `NFNL_SUBSYS_NFTABLES` 原始报文流做结构解析、
寄存器字节级污点分析和链依赖检查。实现只依赖 C++17 标准库。

## 能力

- 严格遍历 `nlmsghdr` 消息流，校验 `nlmsg_len`、消息对齐、`nfgenmsg` 和所有
  `nlattr` 容器。
- 支持 `NLA_F_NESTED` 与 4 字节对齐，嵌套深度硬上限为 16；所有长度与偏移
  计算均做回绕检查。
- 解析规则表达式：`payload`、`meta`、`immediate`、`cmp`、`bitwise`、
  `lookup`、`dynset`、`verdict`。
- 使用 16 个 32 位数据槽加独立 verdict 区，逐字节记录初始化状态、数据类型
  和数据来源。`NFT_REG_1..4` 映射到 16 字节宽的槽位，
  `NFT_REG32_00..15` 映射到 4 字节槽位。
- 拦截未初始化读取、verdict/data 类型混淆、`dreg`/`sreg` 加 `len` 越界、
  payload 协议头越界、未证明的传输层取值、bitwise 长度不匹配。
- 对 immediate/verdict 跳转执行租户链白名单、跨表授权和批处理内环路检测。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

库和测试目标均使用：

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

产物为 `libnft_preflight.a`，公开头文件为 `include/nftv/nftv.h`。

## API

```cpp
#include "nftv/nftv.h"

nftv::Policy policy;
policy.allowed_tables = {"tenant-a"};
policy.allowed_chains = {"tenant-a:input", "tenant-a:forward"};
policy.allowed_jumps["tenant-a:input"] = {"tenant-a:forward"};
policy.allowed_sets = {"ports"};
policy.sets["ports"] = nftv::SetPolicy{4, 4, false};

const auto result = nftv::validate(raw_netlink_stream, stream_size, policy);
if (!result.ok()) {
    for (const nftv::Error& error : result.errors) {
        // error.code, error.offset, error.chain, error.detail
    }
}
```

`validate` 接受连续的 `nlmsghdr` 报文流；每个消息按 `NLMSG_ALIGN(nlmsg_len)`
前进。非 NFT 子系统的 Netlink 控制/批处理消息只做消息长度检查，NFT 子系统的
所有消息都会校验属性结构，`NFT_MSG_NEWRULE` 额外执行规则语义检查。

## 策略语义

- 空 `allowed_tables` / `allowed_chains` 表示不限制。非空时只允许列出的
  canonical `table:chain` 名称。
- `NFT_REG_VERDICT` 的 chain 属性若写成 `table:chain`，表示跨表引用。默认
  禁止；可通过 `allow_cross_table_jumps` 或该源链在 `allowed_jumps` 中的显式
  授权放行。
- `allowed_jumps` 非空时，未列出的源链不得跳转；目标必须在对应集合中。
- `sets` 提供 set 的 key/data 长度。未配置的 set 默认 key 长度 4、data 长度
  4；生产策略应始终显式配置，以便精确检查 lookup/dynset 的寄存器读取。
- 默认要求传输层 payload 访问前已经通过 `nfgenmsg` 地址族或 `meta nfproto`
  确定 IPv4/IPv6，并通过 `payload`/`meta l4proto` 加 `cmp eq` 证明 L4 协议。
  TCP、UDP、ICMP、ICMPv6、SCTP 分别限制到 60、8、8、8、12 字节的协议头边界；
  可用 `transport_header_limit` 收紧。
- `link_header_limit` 和 `network_header_limit` 分别是 link/network payload
  的允许边界，默认 128/60。

## 核验结果

`ValidationResult` 返回第一个阻断错误及统计信息。`Error.offset` 是原始输入
中的绝对字节偏移。错误码覆盖：

- Netlink/nlattr 截断、长度回绕、错误对齐、嵌套超限和预算超限。
- 非法寄存器编号、寄存器区间越界、未初始化字节读取。
- verdict/data 双向类型混淆。
- payload 协议头越界和未证明的传输层偏移。
- bitwise mask/xor 长度与寄存器访问长度不一致。
- 未授权表、链、set，跨租户跳转和链跳转环路。

单元测试位于 `tests/test_validator.cpp`，覆盖合法批处理、legacy/REG32 映射、
越界写入、部分初始化读取、类型混淆、恶意属性长度、深度限制、协议族证明、
跨租户跳转、白名单和环路。
