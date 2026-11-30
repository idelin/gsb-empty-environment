# dnssec_nsec3

零外部依赖、可嵌入 C++17 解析器核心的 DNSSEC NSEC3 否定应答（NXDOMAIN / NODATA）
密码学核验库。内置纯 C++17 的 SHA-1 与 Base32Hex 实现，直接解析原始 DNS 线格式
域名与 NSEC3 RR RDATA（RFC 5155），并实现完整的否定证明校验，用于阻断伪造的
NXDOMAIN/NODATA 与高迭代哈希 DoS 攻击（RFC 9276）。

## 特性

- 严格的线格式域名解析：ASCII 小写规范化、单标签 ≤ 63 字节、总长 ≤ 255 字节，
  拒绝压缩指针、扩展标签类型与一切截断/越界编码。
- 严格的 NSEC3 RDATA 解析：仅接受 `Hash Algorithm = 1`（SHA-1），解析 Opt-Out
  标志位、迭代次数、Salt、20 字节 Next Hashed Owner Name 及 RFC 4034 Type Bit
  Maps；拦截非升序、重复、长度非法与尾随零的位图窗口。
- RFC 9276 防护：`Iterations > 100` 在解析与哈希入口即被拒绝，抵御 CPU 耗尽攻击。
- 精确实现 RFC 5155 §5 迭代哈希 `IH(salt, x, k)` 与小写、无填充的 Base32Hex 编码。
- 环形哈希空间覆盖判定 `nsec3_covers`，正确处理 `owner > next` 的环回区间与
  `owner == next` 的单点区间。
- 四类证明验证：NXDOMAIN、NODATA（含 ENT 与通配符 NODATA）、Unsigned
  Delegation（Opt-Out）、Wildcard Expansion。

## 目录结构

```
include/dnssec/   公共头文件（唯一对外接口）
  common.hpp        错误码、常量、Result<T>
  sha1.hpp          SHA-1（FIPS 180-4）
  base32hex.hpp     RFC 4648 §7 Base32Hex 编解码
  wire_name.hpp     线格式域名解析与规范化
  nsec3.hpp         NSEC3 RDATA 解析与记录结构
  nsec3_hash.hpp    迭代哈希与环形覆盖判定
  verify.hpp        四类否定证明验证入口
src/              实现（编译进库）
tests/test_main.cpp  零依赖单元测试（148 项断言）
```

## 构建与测试

要求支持 C++17 的编译器。默认编译参数为
`-std=c++17 -Wall -Wextra -Wconversion -Werror`，零告警。

使用 CMake（默认走 OBJECT 库，无需静态归档器）：

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

或使用 Makefile：

```sh
make          # 直接用目标文件链接测试程序
make test     # 构建并运行单元测试
make static   # 在存在可用 ar 时额外生成 libdnssec_nsec3.a
```

## 接口速览

```cpp
#include "dnssec/wire_name.hpp"
#include "dnssec/nsec3.hpp"
#include "dnssec/verify.hpp"

using namespace dnssec;

auto name = WireName::parse(wire_bytes);          // 严格线格式解析
auto rr   = Nsec3Rdata::parse(rdata_bytes);       // 严格 RDATA 解析

std::vector<Nsec3Record> records = /* 已验签的 NSEC3 RR */;
ProofResult nx = verify_nxdomain(records, qname);
ProofResult nd = verify_nodata(records, qname, qtype);
ProofResult ud = verify_unsigned_delegation(records, qname);
ProofResult we = verify_wildcard_expansion(records, qname);
```

`ProofResult.status` 取值：

- `ProofStatus::kSecure`：证明成立，可安全给出否定结论。
- `ProofStatus::kInsecureDelegation`：命中 Opt-Out，名称位于未签名委派之下，
  应按不安全区域处理而非判定为伪造。
- `ProofStatus::kBogus`：证明不成立（缺失覆盖、参数不一致、字段非法等），
  具体原因见 `ProofResult.error`（`ErrorCode`）。

## 校验范围与边界

本库负责 NSEC3 否定证明的**名称空间与密码学哈希**核验。NSEC3 RR 自身的 RRSIG
链验证（DNSKEY/DS 信任锚、签名时间与算法协商）由嵌入方的验签层完成；验签通过
后的 NSEC3 记录再交由本库判断其是否构成有效否定证明。所有参与同一证明的
NSEC3 必须共享哈希算法、迭代次数与 Salt，否则返回 `kParameterMismatch`。
