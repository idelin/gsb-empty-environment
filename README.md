# pcapng_audit

面向网络取证平台与 IDS/IPS 离线流量回放网关的 **PCAPNG 不可信抓包静态安全审计库**。
纯 C++17、零第三方依赖（SHA-256 自行实现，FIPS 180-4），以静态库方式嵌入。

## 目录结构

```
include/pcapng_audit/
  pcapng_audit.hpp   公开 API、错误码、统计与接口元数据结构
  sha256.hpp         自实现 SHA-256（流式 update/finish + 一次性 hash）
src/
  pcapng_audit.cpp   块流/端序/选项链/IDB/EPB/epb_hash 审计实现
  sha256.cpp         SHA-256 实现
tests/
  test_pcapng_audit.cpp  零依赖微型测试框架与 PCAPNG 构造器
  test_cases.inc         全部攻防测试用例
CMakeLists.txt
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build          # -Wall -Wextra -Wconversion -Werror
ctest --test-dir build
```

产物为静态库 `libpcapng_audit.a` 与测试可执行文件 `pcapng_audit_tests`。
本仓库 CI 同时以 `-Wpedantic -Wshadow -Wsign-conversion` 额外验证，全部零告警。

## 公开 API

```cpp
#include "pcapng_audit/pcapng_audit.hpp"

pcapng_audit::AuditReport r =
    pcapng_audit::audit(bytes.data(), bytes.size());
if (!r.ok) {
    // r.error            机器可读错误码（见下）
    // r.error_offset     首个违规字节偏移（尽力定位）
    // r.block_index / r.section_index
    // r.message          人类可读描述
}
// r.counters: sections / interfaces / shb/idb/epb/isb/nrb/unknown blocks /
//             epb_hash_verified
```

## 审计规则

### 1. 多 Section、端序与双长度守恒
- 强制首个块为 `SHB (0x0A0D0D0A)`，否则 `FirstBlockNotShb`。
- 每个 `SHB` 依据偏移 8 的 Byte-Order Magic 切换当前 Section 端序：
  `0x1A2B3C4D` 小端、`0x4D3C2B1A` 大端，其余值 `BadByteOrderMagic`；
  端序切换对该 Section 后续所有块即时生效，支持小端/大端混合文件。
- 每个块核验 `Block Total Length >= 12`、32 位对齐、不越出输入流，
  且**块首长度与块尾重复长度精确相等**（`BlockLengthMismatch`），
  所有偏移计算使用 `size_t/uint64_t` 防止 32/64 位回绕。
- `SHB` 版本必须为 `Major=1, Minor=0`；`Section Length` 非
  `0xFFFFFFFFFFFFFFFF` 时，延迟到下一个 `SHB` 或 EOF，
  核验其精确等于该 Section 全部非 `SHB` 块字节总和。

### 2. Option TLV 链与防藏毒
- 对 `SHB/IDB/EPB/ISB/NRB` 尾部选项区按
  `(code, length, value, pad)` 解析，`4 + aligned4(length)` 必须
  无溢出且严格落于选项区内（`OptionOutOfBounds`）。
- 每个选项 1–3 字节对齐填充必须全 `0x00`（`OptionPaddingNonZero`），
  阻断填充区隐蔽通道；`NRB` 记录链使用同一填充规则。
- 非空选项区必须以 `opt_endofopt(0,0)` 精确收尾且其后零剩余字节：
  `code==0 且 length!=0` 报 `EndOfOptWithNonZeroLength`，
  收尾后仍有字节报 `TrailingBytesAfterEndOfOpt`，
  缺少终止符报 `MissingEndOfOptions`。
- 按 PCAPNG 规范的“Multiple allowed? no”选项表拦截同块重复单值选项
  （如 `if_tsresol(9)`、`if_name(2)`、`epb_flags(4)`、ISB 计数器等），
  本地用途码（MSB=1）不做单值约束。

### 3. IDB/EPB 跨块一致性与 epb_hash
- 每个 Section 独立维护接口表；`IDB` 核验 `Reserved==0`，记录
  `SnapLen` 与 `if_tsresol`。
- `EPB` 核验 `Interface ID` 必须存在对应 `IDB`（`BadInterfaceId`）、
  `CapturedLen <= OriginalLen`、`IDB.SnapLen!=0` 时
  `CapturedLen <= SnapLen`（`CapturedExceedsSnapLen`）、
  载荷对齐填充全零，且载荷与选项区精准填满 `Block Total Length`。
- `epb_hash(code=3)` 首字节算法标识为 SHA-256（`0x04`）时，强制选项
  长度为 33 字节，对**捕获载荷**（不含填充）自行计算 SHA-256 并逐字节
  比对：长度不符 `EpbHashBadLength`，摘要不符 `EpbHashMismatch`。
  其它算法标识仅做结构校验并放行（前向兼容）。

## 测试覆盖（25 个用例）

- 合法多 Section：小端+大端混合、`IDB/EPB/ISB/NRB`、SHA-256 `epb_hash` 全通过。
- SHA-256 NIST 向量、跨填充块边界（60 字节）与流式/一次性一致性。
- 首尾长度不等双视图篡改、块过小/未对齐/越界、坏 BOM、坏版本号。
- `Section Length` 精确匹配与不符、选项填充非零、`opt_endofopt` 后藏字节、
  `opt_endofopt` 非零长度、重复单值选项。
- `Interface ID` 越界、`CapturedLen > SnapLen/OriginalLen`、载荷填充非零、
  载荷篡改触发 SHA-256 失配、`epb_hash` 长度非法、`IDB.Reserved!=0`。
