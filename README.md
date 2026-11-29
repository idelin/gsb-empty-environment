# SGX SIGSTRUCT / EINITTOKEN 静态准入核验库

零第三方依赖的 C++17 静态库，用于机密计算集群准入网关和 Intel SGX 飞地签发审核服务。库只读取调用方提供的二进制数据，不分配动态内存（`Policy` 白名单除外），不修改输入。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
```

库目标为 `sgx_verify`，接口头文件为 `include/sgx_verify/sgx_verify.h`。全部源文件以
`-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译。

## 使用方法

```cpp
#include "sgx_verify/sgx_verify.h"

sgxverify::Policy policy;
policy.isv_prod_id = 42;
policy.min_isvsvn = 7;
policy.allowed_mrsigners.push_back(/* 允许的 SHA256(MODULUS) */);

sgxverify::SigstructInfo sig_info;
sgxverify::EinittokenInfo token_info;
sgxverify::Result result = sgxverify::verify_launch(
    sigstruct_bytes,    // std::array<uint8_t, 1808>
    einittoken_bytes,   // std::array<uint8_t, 304>
    policy,
    einittoken_key,     // std::array<uint8_t, 16>
    sig_info, token_info);
```

`result.ok()` 为真时，`sig_info.signed_hash` 是规范签名覆盖域
`SIGSTRUCT[0..127] || SIGSTRUCT[900..1027]` 的 SHA-256，供调用方继续执行 RSA-3072
公钥验签。`sig_info.mrsigner` 是库独立计算的 `SHA256(MODULUS)`。

可单独调用：

- `verify_sigstruct(data, size, policy, info)`
- `verify_einittoken(data, size, verified_sigstruct_info, policy, key, key_size, info)`
- `compute_sigstruct_signed_hash(data, size, digest)`
- `crypto::sha256`、`crypto::aes128_cmac`、`crypto::constant_time_equal`

`EinittokenInfo::computed_mac` 返回库计算的 AES-128-CMAC，便于审计日志记录。

## 二进制布局

采用 Intel SDM 的 1808 字节 SIGSTRUCT 布局（小端）：

| 偏移 | 长度 | 字段 |
| ---: | ---: | --- |
| 0 | 16 | `HEADER` |
| 16 | 4 | `VENDOR` |
| 20 | 4 | `DATE`（BCD，原始字节为 DD/MM/YYlow/YYhigh） |
| 24 (0x18) | 16 | `HEADER2` |
| 40 | 4 | `SWDEFINED` |
| 44 | 84 | `RESERVED1`（必须全零） |
| 128 (0x80) | 384 | `MODULUS` |
| 512 | 4 | `EXPONENT` |
| 516 | 384 | `SIGNATURE` |
| 900 | 4 | `MISCSELECT` |
| 904 | 4 | `MISCMASK` |
| 908 | 20 | `RESERVED2`（必须全零） |
| 928 | 8 | `ATTRIBUTES.FLAGS` |
| 936 | 8 | `ATTRIBUTES.XFRM` |
| 944 | 8 | `ATTRIBUTEMASK.FLAGS` |
| 952 | 8 | `ATTRIBUTEMASK.XFRM` |
| 960 | 32 | `ENCLAVEHASH`（MRENCLAVE） |
| 992 | 32 | `RESERVED3`（必须全零） |
| 1024 | 2 | `ISVPRODID` |
| 1026 | 2 | `ISVSVN` |
| 1028 | 12 | `RESERVED4`（必须全零） |
| 1040 | 384 | `Q1` |
| 1424 | 384 | `Q2` |

注意：Intel SDM 中 `HEADER2` 位于 `0x18`（24），`0x80`（128）是 `MODULUS`
的起点；这是 1808 字节结构的权威布局。

304 字节 EINITTOKEN 布局：

| 偏移 | 长度 | 字段 |
| ---: | ---: | --- |
| 0 | 4 | `VALID` |
| 4 | 44 | 保留区（必须全零） |
| 48 | 8 | `ATTRIBUTES.FLAGS` |
| 56 | 8 | `ATTRIBUTES.XFRM` |
| 64 | 32 | `MRENCLAVE` |
| 96 | 32 | 保留区（必须全零） |
| 128 | 32 | `MRSIGNER` |
| 160 | 32 | 保留区（必须全零） |
| 192 | 16 | `CPUSVNLE` |
| 208 | 2 | `ISVPRODIDLE` |
| 210 | 2 | `ISVSVNLE` |
| 212 | 24 | 保留区（必须全零） |
| 236 | 4 | `MASKEDMISCSELECTLE` |
| 240 | 8 | `MASKEDATTRIBUTESLE` |
| 248 | 8 | `MASKEDXFRMLE` |
| 256 | 32 | `KEYID`（非保留字段） |
| 288 | 16 | `MAC` |

## 策略语义

- `HEADER`、`HEADER2` 与 Intel 常量逐字节比较；`VENDOR` 仅接受 `0` 或 `0x8086`。
- `EXPONENT` 必须为 3；`MODULUS[383]` 最高位必须为 1，确保 3072 位模数。
- `DATE` 按 BCD 解码，年份限定 1900..2099，并校验月份与实际天数（含闰年）。
- `ISVPRODID == policy.isv_prod_id`；`ISVSVN >= policy.min_isvsvn`。
- `SHA256(MODULUS)` 必须与 `policy.allowed_mrsigners` 中至少一项常量时间相等。
- 生产属性固定要求 `MODE64BIT == 1`、`DEBUG == 0`；`PROVISIONKEY`、`EINITTOKENKEY`
  仅在策略显式允许时可置位；未知 flag 位一律拒绝。
- `ATTRIBUTEMASK.FLAGS` 必须同时覆盖 `DEBUG`、`MODE64BIT`、`PROVISIONKEY`、
  `EINITTOKENKEY`，阻断清零掩码放行运行态调试飞地。
- `ATTRIBUTEMASK.XFRM` 必须覆盖基线 `x87|SSE` 以及 `ATTRIBUTES.XFRM` 中所有已声明位。
- `XFRM` 必须包含 `x87|SSE`；`opmask`/`ZMM_Hi256`/`Hi16_ZMM` 必须同时置位 AVX；
  仅允许 x87、SSE、AVX、AVX-512 与 PKRU 位，其余视为保留位。
- `MISCSELECT` 仅允许 `EXINFO` 位，且必须被 `policy.allowed_miscselect` 覆盖。
- `MISCMASK` 必须覆盖 `MISCSELECT` 中所有已声明位，防止 misc 选择被悄然放宽。
- EINITTOKEN 的 `VALID` 必须为 1，全部保留区必须为零。
- EINITTOKEN `MRENCLAVE`/`MRSIGNER` 必须与 SIGSTRUCT 交叉绑定；
  `ATTRIBUTES & ATTRIBUTEMASK` 必须一致；token `DEBUG` 必须为 0。
- `CPUSVNLE` 按 8 个小端 16 位 TCB 分量逐一与 `policy.min_cpusvn` 比较，避免单分量回滚。
- 使用调用方 16 字节 `EINITTOKEN_KEY` 对 `EINITTOKEN[0..287]` 做 RFC 4493
  AES-128-CMAC，并与 `EINITTOKEN[288..303]` 常量时间比较。

## 测试覆盖

`tests/test_sgx_verify.cpp` 使用自生成的生产级 SIGSTRUCT 与带有效 CMAC 的匹配
EINITTOKEN，覆盖：

- SHA-256 与 RFC 4493 AES-128-CMAC 标准向量；
- 合法 SIGSTRUCT + EINITTOKEN 全量通过；
- `HEADER`/`HEADER2`/`VENDOR`/`EXPONENT`/`MODULUS`/保留区/BCD 日期篡改；
- `ISVSVN` 回滚、`ISVPRODID` 失配、未授权 `MRSIGNER`；
- `DEBUG` 置位、`MODE64BIT` 缺失、未授权 `PROVISIONKEY`/`EINITTOKENKEY`；
- `ATTRIBUTEMASK` 四个强制位被清零的掩码绕过；
- `XFRM` 缺少 SSE、AVX-512 依赖违规、XFRM 保留位、XFRM 掩码覆盖缺失；
- EINITTOKEN `VALID`、保留区、`MRENCLAVE`/`MRSIGNER` 失配、属性失配、
  token `DEBUG`、`CPUSVNLE` 回滚；
- EINITTOKEN 单字节篡改（`KEYID` 与 `MAC`）及错误密钥触发 CMAC 失配；
- 长度错误、空指针与签名覆盖域哈希变化。
