自治系统边界路由器（ASBR）控制面在接收并验证 BGPsec（RFC 8205）路由通告前，需要一套可嵌入路由守护进程的 C++17 核验库（零外部依赖，仅提供头文件与库接口，按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译；ECDSA P-256 验签由调用方回调提供，库负责原始线协议解析、待签字节重构与全量防降级校验），直接解析原始 BGP-4 UPDATE 报文与 `BGPsec_PATH`（路径属性类型 33）二进制流。库须实现：1）严格解析 BGP UPDATE 帧、MP_REACH_NLRI（IPv4/IPv6 前缀与前缀长度合法性）及 `BGPsec_PATH` 属性中的 `Secure_Path` 段列表（`pCount`、`Flags` 含 Confed_Segment 位、4 字节 `AS Number`）与 `Signature_Block` 列表（`Algorithm Suite ID = 1`、20 字节 `SKI`、`Signature Length` 与 DER 签名），拦截截断长度、64 位回绕、`Secure_Path` 与 `Signature_Block` 段数不匹配、未知标志保留位非零及尾部悬空字节；2）按 RFC 8205 第 4.2 节逐跳从最新签名向源 AS 反向重构每跳精确的 `to-be-signed` 规范字节串（包含 `Target AS Number`、累计 `Signature Segment`、`Secure_Path` 段、`Algorithm Suite ID`、`AFI`/`SAFI` 与 `NLRI` 前缀），交由调用方验签回调核验每一跳签名与对应 AS 的 RPKI SKI 绑定；3）阻断经典路由劫持与降级攻击：同条 UPDATE 中同时夹带传统 `AS_PATH` 与 `BGPsec_PATH`（RFC 8205 强制禁止）、`pCount=0` 仅允许出现在联邦内部（非联邦段 `pCount=0` 必须拦截防路由泄漏）、AS 路径环路与私网保留 ASN（64512–65534）穿越公网对等体、以及攻击者剥离 `BGPsec_PATH` 退化为未签名 `AS_PATH`（对比已知 BGPsec 邻居策略直接拒收降级）；4）提供完整单元测试覆盖多跳合法 BGPsec UPDATE、非联邦 `pCount=0` 注入、`AS_PATH` 混带、篡改 `Target AS`、长度越界与剥离降级拦截。

# bgpsec-verify

零外部依赖的 C++17 BGPsec（RFC 8205）UPDATE 核验库。库本身不实现任何
密码学运算：ECDSA P-256/SHA-256 验签由路由守护进程通过回调注入，库负责
原始线协议解析、RFC 8205 §4.2 的待签字节（to-be-signed, TBS）重构，以及
全量的防劫持、防降级一致性校验。

## 目录结构

- `include/bgpsec/bgpsec.hpp`：唯一公共头，错误码、解析视图、策略与回调接口。
- `src/bgpsec.cpp`：线协议解析、TBS 重构、语义与防降级校验，编译为静态库。
- `tests/test_bgpsec.cpp`：自包含单元测试（含线协议构造器与模拟验签回调）。
- `CMakeLists.txt`：静态库与测试目标，统一启用严格编译旗标。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

不依赖 CMake 时可直接编译：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
    tests/test_bgpsec.cpp src/bgpsec.cpp -o test_bgpsec
./test_bgpsec
```

库与测试均以 `-std=c++17 -Wall -Wextra -Wconversion -Werror`（另加
`-pedantic`、`-Wshadow` 验证）零告警编译。

## 核心接口

- `parse_update(Span<const uint8_t>, ParsedUpdate&)`：解析完整 BGP-4 UPDATE
  帧，抽取 `AS_PATH`、`MP_REACH_NLRI` 与 `BGPsec_PATH`，校验 16 字节 marker、
  帧长度、属性边界与扩展长度。
- `parse_mp_reach(...)`：解析 AFI/SAFI、下一跳与单条 NLRI，校验 IPv4/IPv6
  前缀长度、主机位归零与 SAFI=1。
- `parse_bgpsec_path(...)`：解析 `Secure_Path` 段（`pCount`、`Flags`、4 字节
  ASN）与 `Signature_Block`（强制 `Algorithm Suite ID = 1`、20 字节 SKI、
  DER 签名），拦截截断、回绕、段数不匹配、保留位非零与悬空字节。
- `validate_secure_path(...)`：`pCount` 单调序列、非联邦段 `pCount=0` 注入、
  AS 环路与公网对等体上的私网 ASN（64512–65534）。
- `build_tbs(...)`：按 §4.2 重构单跳规范 TBS，含 Target AS、Local AS、累计
  Signature Segment、Secure_Path 段、Algorithm Suite 与 AFI/SAFI/NLRI 三元组。
- `validate_update(...)`：顶层入口，从最新签名向源 AS 反向逐跳调用
  `VerifyCallback`，并执行 `AS_PATH`/`BGPsec_PATH` 混带与剥离降级策略。

## 验签回调

`VerifyCallback` 收到 `HopVerification`，其中携带签名 AS、SKI、DER 签名与该跳
精确的 TBS 字节。守护进程在此绑定 RPKI SKI 并调用 ECDSA P-256 验签；返回
`false` 即令整跳验证失败并返回 `SignatureVerificationFailed`。

## 安全策略（PeerPolicy）

- `expect_bgpsec=true` 时，缺失 `BGPsec_PATH` 的 UPDATE 直接判为
  `DowngradeFromBgpsecPeer`，阻断属性剥离降级。
- `public_peer=true` 时，非联邦段中的私网 ASN 判为
  `PrivateAsnOnPublicPeer`；联邦内部（Confed_Segment 位置 1）豁免。
- 同条 UPDATE 同时出现 `AS_PATH` 与 `BGPsec_PATH` 判为
  `AsPathAndBgpsecMixed`。

所有长度运算使用饱和加法/乘法辅助函数，防止 64 位回绕导致的越界读。
