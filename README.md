# peauth — 零依赖 C++17 Authenticode PE 哈希与结构核验库

面向终端安全防护网关离线校验 Windows PE32/PE32+ 完整性的可嵌入库。直接解析
原始 PE 字节流，内置纯 C++17 SHA-256（FIPS 180-4），无任何第三方依赖；
以 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译通过（在
Apple Clang 21 上额外叠加 `-Wsign-conversion -Wshadow -Wpedantic` 同样干净）。

核心能力：

- 严格解析 DOS Header（`MZ`、`e_lfanew` 边界）、`PE\0\0` 签名、COFF File
  Header、Optional Header（`0x10b` PE32 / `0x20b` PE32+）与全部 Section Header；
  精确给出 `CheckSum`（Optional+64）与 `IMAGE_DIRECTORY_ENTRY_SECURITY`
  （PE32 Optional+128 / PE32+ Optional+144）的文件偏移。
- 拦截节原始偏移越界、节文件区间重叠、`SizeOfHeaders` 越界/盖不住节表、
  安全目录表越界或与节区重叠等节表混淆攻击。
- 严格按 Microsoft Authenticode 规范分段重建 PE 映像 SHA-256，并与证书内
  `SpcIndirectDataContent` 的 `DigestInfo` 摘要做常量时间比较。
- 落实 CVE-2013-3900（`EnableCertPaddingCheck`）加固：校验文件末尾
  `WIN_CERTIFICATE`（`dwLength` / `wRevision=0x0200` /
  `wCertificateType=0x0002`）与内部 PKCS#7 DER 顶层 TLV 长度，拒绝证书表后
  存在未哈希 Overlay、以及 `dwLength` 超出 DER 长度 + 8 字节对齐填充上限的
  尾部夹带载荷（并校验规范对齐与零填充）。
- 自带 15 个测试用例 / 150 项断言的零依赖单元测试，覆盖任务要求的全部场景；
  另有 Node.js `crypto` 独立参考实现的端到端交叉校验脚本。

## 目录结构

```
include/peauth/
  sha256.hpp         纯 C++17 SHA-256、常量时间比较、hex 编码
  pe.hpp              错误码、PeInfo/SectionHeader、解析 API 与小端读取
  asn1.hpp            严格 DER TLV 解析与 OID 解码
  authenticode.hpp    核验选项/报告、哈希重建与 verifyAuthenticode API
src/
  sha256.cpp  asn1.cpp  pe_parser.cpp  spc_digest.cpp  authenticode.cpp
tests/
  der_builder.hpp     合成忠实 PKCS#7/SpcIndirectDataContent DER 的编码器
  pe_fixture.hpp       PE32/PE32+ 映像构造器 + 独立分段参考哈希 + 攻击变体
  test_main.cpp        自定义断言测试套件（支持 --dump <dir> 导出夹具）
tools/pe_verify.cpp   命令行核验工具（--json，可作为嵌入用法示例）
scripts/
  run_tests.sh         一键 CMake 配置/构建/CTest
  crosscheck.mjs       与 Node 独立参考实现的端到端交叉校验
CMakeLists.txt
```

## 构建与测试

```sh
# 方式一：脚本（自动使用任务环境自带 clang++/cmake）
scripts/run_tests.sh

# 方式二：手动 CMake
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

# 直接用任务要求的严格标志编译库（零告警）
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -O2 -Iinclude \
  -c src/sha256.cpp -o sha256.o   # 其余 src/*.cpp 同理
```

构建产物：静态库 `build/libpeauth.a`、CLI `build/pe_verify`、测试
`build/peauth_tests`。测试退出码非 0 即有失败。

CLI 用法：

```sh
build/pe_verify path/to/file.exe          # 人类可读报告
build/pe_verify --json path/to/file.exe   # 机器可读 JSON
```

退出码：`0` 核验通过；`1` 结构/摘要/加固校验失败；`2` 用法或读取错误。

## 嵌入 API

```cpp
#include "peauth/authenticode.hpp"

std::vector<std::uint8_t> image = /* 原始 PE 字节流 */;
peauth::VerifyOptions options;            // enableCertPaddingCheck 默认 true
peauth::AuthenticodeReport report = peauth::verifyAuthenticode(image, options);

if (report.error == peauth::ErrorCode::Ok && report.digest_verified) {
    // report.computed_digest / report.declared_digest 均为 32 字节 SHA-256
} else {
    // peauth::errorCodeToString(report.error) 给出稳定的失败原因
}
```

也可分层使用：`peauth::parsePe()` 做结构解析与偏移定位，
`peauth::computeAuthenticodeSha256()` 只重算映像摘要，
`peauth::inspectAttributeCertificate()` 只做证书表/CVE 加固与摘要提取。

## Authenticode 哈希分段（与实现一一对应）

| 段 | 范围 | 处理 |
| --- | --- | --- |
| 1 | `[0, checksumOffset)` | DOS+PE 签名+COFF+Optional 至 CheckSum 前 |
| 2 | `[checksumOffset+4, securityDirOffset)` | 跳过 4 字节 CheckSum |
| 3 | `[securityDirOffset+8, sizeOfHeaders)` | 跳过 8 字节安全目录项 |
| 4 | 各非空节 `[PointerToRawData, +SizeOfRawData)` | 按 PointerToRawData 升序 |
| 5 | `[SizeOfHeaders, certOffset)` 中未被节覆盖的合法间隙/Overlay | 证书表整体排除 |

`checksumOffset = e_lfanew + 24 + 64`；安全目录项偏移为
`e_lfanew + 24 + (PE32 ? 96 : 112) + 4*8`。

## CVE-2013-3900 加固判定

1. 安全目录 `VirtualAddress` 对安全目录是**文件偏移**；目录声明表范围
   `[certOffset, certOffset+Size)` 必须完整落在文件内，且其末尾必须等于
   文件大小（证书表位于物理末尾；其后字节一律视为未签名 Overlay 拒绝）。
2. 逐条解析 `WIN_CERTIFICATE`：`dwLength >= 8`、`wRevision==0x0200`、
   `wCertificateType==0x0002`，记录不得超出目录表。
3. 证书载荷必须是合法 DER 顶层 SEQUENCE；取其 TLV 总长度 `derTotal`。
4. 长度上限：`dwLength <= 8 + derTotal + 8`（头部 + DER + 至多一个 8 字节
   对齐量子），超出即 `CertPaddingTooLarge`（尾部夹带载荷）。
5. 规范加固：`dwLength` 须等于 `alignUp8(8 + derTotal)`，且最小对齐填充
   字节全为 0，否则 `CertPaddingInvalid`（等价 `EnableCertPaddingCheck=1`）。

## 测试覆盖

`peauth_tests` 覆盖（15 个用例 / 150 项断言）：

- SHA-256 FIPS 已知向量（空串、`abc`、56 字节双块向量）与任意分块流式等价性；
  常量时间比较；DER TLV/OID 与畸形长度拒绝。
- 合法 PE32 与 PE32+ 的完整 Authenticode 摘要重建（含偏移常量、算法 OID、
  声明/重算摘要一致、含 `SizeOfRawData=0` 空节）。
- 节表乱序（表头顺序与 `PointerToRawData` 相反）时按 raw 偏移排序哈希，
  且结果区别于朴素表序哈希。
- 证书前 Overlay 参与哈希并通过核验。
- CVE-2013-3900 证书填充夹带 32 字节恶意载荷被 `CertPaddingTooLarge` 拒绝；
  关闭加固开关后同一文件摘要仍匹配，证明拦截点正是填充校验。
- 证书表后追加 Overlay 被 `CertificateNotAtEnd` 拒绝。
- 畸形 `e_lfanew`（超界/过小）拒绝；`MZ`/PE 签名/Optional Magic 畸形拒绝。
- 节区间重叠、节超出 EOF、`SizeOfHeaders` 越界拒绝。
- 篡改节内容 / 篡改证书内声明摘要均得到 `DigestMismatch`；无签名 PE 报告
  `NoSecurityDirectory`；错误的 `wRevision`/`wCertificateType` 拒绝。

独立交叉校验（用 C++ 测试夹具导出 + Node `crypto` 独立实现同一分段与 DER
提取，再比对 `pe_verify --json`）：

```sh
build/peauth_tests --dump "$TMPDIR/peauth-fixtures"
node scripts/crosscheck.mjs "$TMPDIR/peauth-fixtures" ./build/pe_verify
```

当前环境结果：4 个合法夹具的 Node 与 C++ 摘要逐字节一致，3 个攻击夹具均被
正确拒绝（`CROSSCHECK OK`）。

## 范围边界

本库负责 PE 结构完整性、Authenticode 映像摘要重建与证书表结构/CVE 加固，
以及摘要常量时间比对；**不**包含 PKCS#7 签名值的密码学验签与 X.509 证书链/
信任锚校验——那属于检测引擎的信任层。库的 SHA-256 仅用于摘要重建；若后续
需要验签，可在 `inspectAttributeCertificate` 取得的 DER 上接入引擎自带的
密码学栈，而无需改动解析与哈希逻辑。
