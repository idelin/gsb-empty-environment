# TI K3 HS-SE 启动证书与 FWL 离线裁决库

零外部依赖的 C++17 静态库，用于在宿主签名审计或仿真环境中复现：

- 极简但严格的 ASN.1 DER 解析；
- X.509 启动证书中的 TI 专有扩展裁决；
- SMPK/BMPK、KEYCNT、SWREV、UID 等 eFuse 策略检查；
- 调用方注入 RSA/ECDSA 验签回调；
- TI-SCI 风格的片上防火墙区域与权限仲裁。

## 目录

```text
include/ti/secure/   公共头文件
src/                 DER、SHA-512、证书、固件、验签、FWL 实现
tests/test_main.cpp  单元测试与 DER/X.509 测试向量构造器
```

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

只构建库：

```sh
cmake -S . -B build -DTI_K3_BUILD_TESTS=OFF
cmake --build build
```

## 设计约束

### 严格 DER

`ti::secure::der::parse()` 会拒绝：

- 非最短长度编码，包括对小于 128 的值使用长格式；
- 不定长编码与长格式长度前导零；
- 顶层或任意容器内的多余尾字节；
- 负数 INTEGER、冗余符号扩展、空 INTEGER；
- 高标签号与 OID 子标识符的非最短编码；
- BOOLEAN 非 `0x00`/`0xFF`、BIT STRING 非法未使用位；
- 超过 16 层的嵌套（根节点为第 1 层）。

`parse_prefix()` 用于从“证书 + 载荷”裸拼接镜像中截取首个严格 DER 值。

### 固件头

`extract_firmware()` 接受两种布局。

第一种是 `TIHS` 小端头（32 字节）：

```text
offset  size  field
0       4     magic = "TIHS"
4       4     version = 1
8       4     header_size >= 32
12      4     certificate_offset
16      4     certificate_length
20      4     payload_offset
24      4     payload_length
28      4     reserved_flags = 0
```

证书与载荷范围必须位于镜像内且不重叠。第二种布局是偏移 0 处直接放一个 DER 证书，其后全部字节视为载荷。

### TI 扩展

每个 X.509 Extension 的 `extnValue` 是 OCTET STRING，内部再放一个严格 DER 值：

```text
1.3.6.1.4.1.294.1.1 Boot Info
  SEQUENCE { coreId INTEGER, loadAddress INTEGER, imageType INTEGER }
  兼容旧版字段顺序 SEQUENCE { coreId, imageType, loadAddress }
  imageType: 0=SBL, 1=SYSFW, 2=BoardCfg

1.3.6.1.4.1.294.1.2 Image Integrity
  SEQUENCE { imageLength INTEGER, sha512 OCTET STRING (64 bytes) }
  或 TI 原生布局
  SEQUENCE { shaType OID, sha512 OCTET STRING (64 bytes), imageLength INTEGER }
  shaType 必须为 2.16.840.1.101.3.4.2.3 (SHA-512)

1.3.6.1.4.1.294.1.3 Software Revision
  INTEGER

1.3.6.1.4.1.294.1.8 Debug
  SEQUENCE { deviceUid, levelMask INTEGER }
  deviceUid: OCTET STRING(1..64 bytes)、INTEGER(64-bit)，或
             SEQUENCE { word0 INTEGER, ... }（1..8 个 32 位字）
```

Debug 掩码定义：`JTAG=0x01`、`TRACE=0x02`、`MEMORY=0x04`、`SECURE=0x08`。eFuse UID 使用可变长度字节串，证书 UID 必须与其逐字节完全一致。未知位、超出策略允许位或无 UID 精确绑定都会导致证书被拒绝；合法但为零的掩码表示“不授予调试”，启动仍可通过。

### eFuse 与密钥选择

- `KEYCNT=1`：仅 SMPK 生效；BMPK 证书拒绝。
- `KEYCNT=2`：SMPK 已吊销；即使验签回调成功，SMPK 证书仍以 `RootKeyRevoked` 拒绝，只有 BMPK 生效。
- 其他 `KEYCNT`：拒绝。
- 根密钥哈希是完整 DER 编码 `SubjectPublicKeyInfo` 的 SHA-512，与对应 eFuse 64 字节哈希常量时间比较。
- `cert.swrev >= efuse.swrev[imageType]`，降低修订号即 `SoftwareRevisionRollback`。
- 载荷长度必须与 Image Integrity 声明一致，载荷 SHA-512 必须与声明一致。

### 签名回调

签名数学本身由调用方注入：

```cpp
policy.signature_verifier = [](const ti::secure::SignatureVerificationInput& in) {
    // in.subject_public_key_info
    // in.tbs_certificate
    // in.signature / in.signature_unused_bits
    // in.signature_algorithm_oid
    return verify_rsa_or_ecdsa(...);
};
```

库在调用回调前已经完成活跃根密钥哈希比对，因此已吊销 SMPK 签发的镜像不会进入验签回调。

## FWL 仲裁

`ti::secure::fwl::Firewall` 固定容量为 16 个区域，其中始终包含 1 个背景区，最多 15 个前景区。

- 地址为 48 位，`[start, end)` 半开区间，起止均需 4KB 对齐，`end` 最大为 `2^48`。
- 背景区与前景区可重叠；地址命中前景区时忽略背景区，由前景区覆盖。
- 多个前景区重叠时允许配置，但访问权限按位 AND 合并，任一区域拒绝即整体拒绝。
- 每个区域有 3 个权限槽。精确 `priv_id` 槽优先于通配槽 `0xC3`；同类多槽按位 AND 合并。
- 16 位权限掩码布局：

```text
bits 0..3    non-secure user        R W C D
bits 4..7    non-secure supervisor  R W C D
bits 8..11   secure user            R W C D
bits 12..15  secure supervisor      R W C D
```

`R/W/C/D` 对应读、写、缓存、调试。区域只能由 `owner_priv_id` 修改；`LOCK` 只能由所有者一次性置位，置位后不可修改或解锁。

## 使用示例

```cpp
#include "ti/secure/verification.hpp"

ti::secure::EFuseState fuse;
fuse.keycnt = 1;
fuse.smpk = smpk_hash;
fuse.bmpk = bmpk_hash;
fuse.swrev = {4, 5, 6};
fuse.uid = device_uid;

ti::secure::VerifyPolicy policy;
policy.efuse = fuse;
policy.expected_image_type = ti::secure::ImageType::Sbl;
policy.signature_verifier = [](const ti::secure::SignatureVerificationInput& in) {
    return rsa_or_ecdsa_verify(in);
};

auto result = ti::secure::verify_boot_image(ByteView(image), policy);
if (!result.ok) {
    // result.error.code / result.error.message
}
```

## 测试覆盖

单测覆盖：

- SHA-512 标准向量与增量摘要；
- 非最短长度、尾字节、负/非规范 INTEGER、OID、BIT STRING、超过 16 层嵌套；
- 证书字段解析、重复扩展拒绝；
- SMPK 生效、SMPK 吊销切换 BMPK、错配根证书、验签回调拒绝；
- SWREV 回滚、等于/高于阈值通过；
- 镜像长度与摘要不一致、镜像类型错配；
- Debug UID 跨设备复用阻断、非法调试位、零调试位与策略位限制；
- FWL 背景/前景覆盖、前景重叠最严格拒绝、精确槽与通配槽、安全/特权矩阵、所有者与 LOCK、16 区域上限、对齐和 48 位边界。

## 边界说明

- 本库不实现 RSA/ECDSA 数学运算、证书链信任构建，也不承担 RFC 5280 的名称、有效期和策略约束；这些属于调用方签名审计服务。
- 未识别的扩展会被忽略；四个 TI 扩展如重复出现则拒绝，避免歧义。
- DER `Node` 中的 `ByteView` 引用调用方输入缓冲区，解析结果生命周期内输入必须保持有效；`Certificate` 会自持证书 DER 副本。
