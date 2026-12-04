# HABv4 静态准入审计库

面向 NXP i.MX HABv4 引导镜像签发与安全启动审计宿主的零外部依赖 C++17
静态库。库直接解码原始二进制中的 IVT、Boot Data、DCD 与 CSF，核算
`Authenticate Data` 覆盖域，校验 SRK 根密钥哈希/吊销索引、CSF 命令顺序、
密钥绑定和 Closed 生命周期 `Unlock` 策略，并把非对称签名验证留给宿主回调。

## 审计能力

- IVT：校验 `0xD1` Tag、大端长度 `0x0020`、版本 `0x40..0x43`；按小端读取
  `entry`、`dcd`、`boot_data`、`self`、`csf`。
- Boot Data：按小端解析 `start/length/plugin`，使用 64 位算术检查溢出，
  并要求加载区间完整覆盖 IVT `self` 与 32 字节 IVT。
- 地址映射：以 IVT 中 `self` 物理地址锚定 IVT 文件偏移，将所有物理地址
  无歧义映射为文件偏移；所有 TLV 读取均有边界检查。
- DCD：按大端解析 `0xD2` 块及 `Write Data(0xCC)`、`Check Data(0xCF)`、
  `NOP(0xC0)`；检查 1/2/4 字节宽度和对齐，按宿主半开寄存器白名单仲裁，
  并额外标记 OCOTP、CSU、SNVS 等敏感控制器访问。
- CSF：按大端解析 `0xD4` 命令序列，校验
  `Install SRK(0x12)`、`Install CSFK(0x13)`、`Authenticate CSF(0x15)`、
  `Install Key(0x14)`、`Authenticate Data(0x16)` 的规范先后顺序。
- SRK：提取 SRK Table 原始字节并计算 SHA-256，与 OTP `SRK_HASH` 常量时间
  比较；校验表索引范围并拦截 `SRK_REVOKE` 吊销索引。
- 覆盖完整性：合并全部 `Authenticate Data` 区块，检查 IVT、Boot Data、有效
  DCD、Payload 以及它们之间的对齐/间隙是否被连续覆盖；拦截越界块和未签名
  间隙。
- 签名回调：每个 `Authenticate Data` 命令生成只读区域视图，调用宿主
  `SignatureVerifier`；回调异常或返回失败都会形成错误结论。
- 生命周期：`Closed` 策略下出现任意 `Unlock(0xB2)` 即拒绝；`Open` 下仅记录
  Information。

## 目录结构

```text
include/hab_audit/hab_audit.hpp   # 公共 API、策略、报告结构
src/hab_audit.cpp                 # IVT/DCD/CSF 解码与仲裁流水线
src/sha256.cpp                    # 零依赖 SHA-256 与常量时间比较
src/codec.hpp                     # 端序读取、Cursor、地址映射
tests/image_factory.hpp           # 可生成合规/攻击镜像的测试工厂
tests/test_hab_audit.cpp          # 14 组 C++ 断言测试
CMakeLists.txt                    # 静态库、CTest、安装规则
```

## 构建与测试

需要支持 C++17 的编译器和 CMake 3.16+，无第三方依赖。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行测试二进制：

```sh
./build/hab_audit_tests
```

macOS 受限 shell 中若 `/usr/bin/ar` 的 `xcode-select` 垫片失败，可让 CMake
探测 Command LineTools 自带归档器：

```sh
mkdir -p "$TMPDIR/hab-bin"
ln -sf /Library/Developer/CommandLineTools/usr/bin/ar "$TMPDIR/hab-bin/ar"
ln -sf /Library/Developer/CommandLineTools/usr/bin/ranlib "$TMPDIR/hab-bin/ranlib"
PATH="$TMPDIR/hab-bin:$PATH" cmake -S . -B build
PATH="$TMPDIR/hab-bin:$PATH" cmake --build build -j
```

## 快速接入

```cpp
#include "hab_audit/hab_audit.hpp"

#include <vector>

int main() {
  std::vector<std::uint8_t> image = /* 原始 HABv4 镜像 */;

  habaudit::Policy policy;
  policy.lifecycle = habaudit::Lifecycle::Closed;
  policy.allowed_dcd_ranges.push_back(
      habaudit::RegisterWindow{0x020E0000u, 0x020F0000u, "IOMUXC"});

  policy.have_srk_hash = true;
  policy.srk_hash = /* 32 字节 OTP SRK_HASH */;
  policy.revoked_srk_indices = {0};

  // 生产宿主应在此执行 HAB 实际使用的 RSA/ECDSA 验签，
  // 并对 request.regions 拼接出的覆盖字节计算/校验摘要。
  policy.verify_signature =
      [](const habaudit::SignatureRequest& request, std::string* error) {
        (void)request;
        (void)error;
        return true;
      };

  habaudit::AuditReport report = habaudit::audit_image(image, policy);
  for (const habaudit::Finding& finding : report.findings) {
    // finding.code / message / image_offset / physical_address
  }
  return report.accepted ? 0 : 1;
}
```

也可以使用 `habaudit::audit_file(path, policy)` 直接读取镜像文件。

## 线格式约定

IVT 与 Boot Data 的地址字段按小端读取；IVT 头长度和所有 DCD/CSF TLV 长度、
地址、寄存器值按大端读取。默认 IVT 位于文件偏移 0；若镜像把 IVT 放在介质
偏移处，可通过 `ParseOptions::ivt_file_offset` 指定。

地址映射公式为：

```text
file_offset = ivt_file_offset + (physical_address - IVT.self)
```

DCD `Write Data` 的标准审计布局为：

```text
CC | length(BE16) | parameter/width(1,2,4) | address(BE32) | value(BE32)
```

总长度通常为 12 字节；解码器也接受宽度值紧凑排列的 `8 + width` 变体。
`Check Data` 标准布局包含 `address`、`mask`、`expected` 三个大端 32 位值和
一个 `count` 字节，总长度 17；同时接受紧凑宽度变体。

CSF `Authenticate Data` 的审计负载布局为：

```text
tag(0x16) | length(BE16) | version
flags(u8) | key_index(u8) | block_count(BE16)
block[0]: physical_address(BE32) | length(BE32)
...
signature_length(BE32) | signature_bytes
```

`Install SRK` 命令在偏移 4 处给出 SRK Table 地址和长度，偏移 12 为表项数
（1..4），偏移 13 为选中索引。测试工厂 `tests/image_factory.hpp` 生成的
镜像与上述布局一致。

## 测试场景

| 场景 | 测试 | 关键结果码 |
| --- | --- | --- |
| 合规 Closed/Open 镜像 | `test_compliant_image_accepts` | 报告接受、覆盖完整、签名回调通过 |
| 签名间隙注入 | `test_signature_gap_injection_rejected` | `COVERAGE_UNSIGNED_GAP` |
| DCD 写 OCOTP 越界 | `test_dcd_out_of_bounds_write_rejected` | `DCD_WRITE_OUTSIDE_WHITELIST` / `DCD_SENSITIVE_CONTROLLER` |
| DCD 宽度地址未对齐 | `test_dcd_alignment_rejected` | `DCD_ALIGNMENT_INVALID` |
| 命中吊销 SRK 索引 | `test_revoked_srk_rejected` | `SRK_INDEX_REVOKED` |
| Closed 态夹带 Unlock | `test_closed_unlock_rejected` | `CSF_UNLOCK_IN_CLOSED` |
| Closed 合规镜像无 Unlock | `test_closed_clean_image_accepted` | 接受 |
| SRK 哈希不匹配 | `test_bad_srk_hash_rejected` | `SRK_HASH_MISMATCH` |
| 伪造越界 SRK 索引 | `test_forged_srk_index_rejected` | `SRK_INDEX_OUT_OF_RANGE` |
| 载荷篡改 | `test_tampered_payload_signature_rejected` | `SIGNATURE_VERIFICATION_FAILED` |
| IVT 截断 | `test_truncated_ivt_rejected` | `IVT_TRUNCATED` |

测试还包含 SHA-256 已知答案和常量时间比较检查。当前测试已在
Apple Clang 21、C++17 下通过普通构建、CTest 以及
AddressSanitizer/UBSan 构建。

## 安全边界

该库执行静态结构与策略仲裁，不会模拟执行 DCD 或 CSF。库内提供 SHA-256 和
常量时间比较，但不内置 RSA/ECDSA 私钥或非对称验签；真实 HABv4 签名验证必须
由宿主回调接入受信任的密码实现。内置敏感寄存器区间是面向常见 i.MX 地址的
防御性提示，最终 DCD 允许范围应由签发宿主按具体 SoC、板级寄存器手册和
生产策略显式配置。
