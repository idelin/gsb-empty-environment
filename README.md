# ech_verify

零外部依赖的 C++17 Encrypted Client Hello（ECH，RFC 9849 / draft-ietf-tls-esni，
ECH 版本 `0xfe0d`）服务端（Client-Facing Server）核验库。库负责原始 TLS 线协议帧
解析、`ECHConfigList`/`ECHConfig` 与 `ClientHelloOuter`/`EncodedClientHelloInner`
解码、`ech_outer_extensions` 重构以及全部防降级/防混淆校验；HPKE AEAD 解密由嵌入
引擎通过回调提供，库本身不实现任何密码学运算，仅依赖 C++17 标准库。

## 特性与安全不变量

- **严格二进制解析**：所有整数均大端读取，统一通过边界检查游标 `Reader` 访问；
  任何长度前缀越界、截断或尾部垃圾字节都返回明确错误，绝不越界读。
- **ECHConfigList/ECHConfig**：校验版本 `0xfe0d`、HPKE KEM/KDF/AEAD 标识符白名单
  （RFC 9180 注册表，可通过 `allow_unknown_hpke_ids` 放开）、`maximum_name_length`、
  `public_name` 的合法 DNS 名称（RFC 1035 preferred name syntax），并拒绝尾部垃圾。
- **外层 ECH 扩展（`0xfe0d`）**：区分 `outer(0)` 与 `inner(1)`；校验 `config_id`
  能匹配到某个 ECHConfig、KEM/KDF/AEAD 套件与配置一致，以及 `enc`、`payload` 的
  长度边界（空值、溢出均拒绝）。
- **ClientHelloInner 重构**：
  - `legacy_version` 必须为 `0x0303`；
  - 内层 `legacy_session_id` 必须为空，阻断与外层会话 ID 的长度混淆，重构时再从
    外层继承；
  - 展开 `ech_outer_extensions`（`0xfd00`）：引用顺序必须与外层在线顺序严格一致、
    无重复引用、不得引用 `encrypted_client_hello` 或 `ech_outer_extensions` 自身，
    引用必须能在外层解析到；重构后的内层不得出现重复扩展类型。
- **安全不变量**：内层必须显式携带 `encrypted_client_hello(type=inner)` 空扩展；
  `supported_versions` 仅允许 TLS 1.3（出现 `0x0303` 及更低版本即判定降级）；外层
  SNI 必须与 `ECHConfig.public_name` 精确匹配（按 DNS 名做大小写不敏感比较）；
  `EncodedClientHelloInner` 的全部尾部填充字节必须为 `0x00`，阻断填充侧信道。
- **HPKE 回调**：库计算 HPKE `info = "tls ech" || 0x00` 与 AAD（完整外层
  ClientHello 握手消息：`type(1)=client_hello || uint24 length || body`），连同
  `enc`、`payload`、原始 `HpkeKeyConfig` 一并交给回调；回调返回失败即映射为
  `kHpkeDecryptFailed`。

## 目录结构

- `include/ech_verify/ech_verify.h`：唯一公共头文件（API、状态码、数据结构）。
- `src/`：静态库实现（配置解析、ClientHello/TLS 记录解析、核验主流程）。
- `tests/`：零依赖最小测试框架、线协议构造器与 39 个单元/模糊测试。

## 集成方式

```cpp
#include "ech_verify/ech_verify.h"

using namespace ech_verify;

static bool my_hpke_decrypt(void* ctx, const HpkeDecryptRequest& req,
                            std::vector<std::uint8_t>* plaintext) {
  // 用引擎自带的 HPKE（RFC 9180 setup_base_s + AEAD open）实现：
  //   kem_id/kdf_id/aead_id、key_config、enc 决定私钥解密；
  //   info=req.info、aad=req.aad、密文=req.aead_encrypted_ch。
  // 成功写入 *plaintext 并返回 true；认证失败返回 false。
}

VerifyOptions opts;
opts.decrypt_fn = &my_hpke_decrypt;
VerifyResult r = verifyEch(ech_config_list_bytes, outer_tls_record, opts);
if (!r) { /* r.status / r.detail 描述拒绝原因，按 ECH 规范走降级路径 */ }
// r.inner 为重构后的 ClientHelloInner，r.reconstructed_inner 为其规范线编码。
```

所有 `ByteView` 均为非持有视图，其生命周期不得短于调用；`VerifyResult` 中的
`reconstructed_inner` 与 `plaintext` 为自持有的 `std::vector`。

## 构建与测试

严格按要求的告警等级编译（零告警）：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
  -Iinclude -Isrc -c src/*.cpp
```

CMake（静态库 + 测试）：

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

测试覆盖合规重构、非全零填充注入、`ech_outer_extensions` 乱序/重复/自引用/越界、
TLS 1.2 降级、`legacy_session_id` 混淆、外层 ECH 帧各类畸形，以及 2000 轮随机/
变异模糊输入（在 `-fsanitize=address,undefined` 下运行无内存与未定义行为问题）。
