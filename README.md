# EMV Offline Data Authentication Core

零第三方依赖的 C++17 EMV 脱机数据认证核验库，面向公共交通闸机、离线支付终端等不能联网校验卡片的主机。库负责解析、结构校验、证书链恢复数据核验、CDA 动态数据校验和预测数单次消费；RSA 公钥模幂恢复与哈希计算由调用方注入。

## 已实现的安全边界

- 严格 EMV BER-TLV 解码，支持 1/2/3 字节标签，拒绝超过三字节的标签、首续字节低 7 位为 0 的非最短标签，以及不定长、0x83+ 和非最短的 `0x81`/`0x82` 长度。
- 对 `90`、`9F46`、`9F4B`、`9F26`、`5A` 等关键标签检查原始/构造位；同作用域内重复立即拒收，跨作用域或跨数据集的重复也会在 ODA 提取阶段拒收。
- 校验 ISO/IEC 9796-2 发卡行证书：`6A` 头、格式 `02`、`BC` 尾、发卡行标识与 PAN 前缀/`F` 填充、`MMYY` 有效期、`92` 余项与 `9F32` 指数哈希。
- 校验 ICC 证书：格式 `04`、PAN 匹配、`9F48` 余项、`9F47` 指数和由 `9F4A` 组装出的静态数据哈希。
- 默认要求 `9F4A` 包含 `82`，并按标签列表顺序把 AIP 原文等标签值追加到静态认证数据，防止漏含 AIP 的降级绕过。
- 按 AIP 与终端策略阻止 CDA/DDA 能力卡降级到 SDA；CDA 还要求 SDAD 的 CID、应用密文、交易哈希码与响应一致。
- CDA 交易哈希输入严格拼接实际 PDOL/CDOL1/CDOL2 数据与 GENERATE AC 响应中的 `9F27`、`9F36`、`9F10` TLV；SDAD 自身哈希再绑定终端下发的 4 字节 UN。
- 有界 UN 消费表支持签发、原子预留、成功后提交和失败回滚。过期、未签发、响应不匹配或已消费的 UN 均被拒绝。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

关闭测试或安装：

```sh
cmake -S . -B build -DEMV_ODA_BUILD_TESTS=OFF
cmake --build build
cmake --install build --prefix /path/to/prefix
```

安装后的 CMake 目标为 `emv::oda`：

```cmake
find_package(emv_oda CONFIG REQUIRED)
target_link_libraries(payment_terminal PRIVATE emv::oda)
```

## 回调约定

```cpp
using emv::HashFunction =
    std::function<Bytes(emv::HashAlgorithm, const Bytes&)>;

using emv::RsaRecoverFunction =
    std::function<Bytes(const emv::RsaPublicKey&, const Bytes& signature)>;
```

- `RsaRecoverFunction` 接受模数、指数和证书/签名值，返回 `signature^exponent mod modulus`。返回值长度必须等于模数字节长度；库不自行做 RSA 运算。
- `HashFunction` 当前支持 EMV 算法指示 `0x01`（SHA-1，20 字节）和 `0x02`（SHA-256，32 字节），返回长度必须与算法匹配。
- 两个回调都由宿主的可信密码模块实现。不要把不可信卡片数据或网络输入直接作为回调实现的一部分。

## 最小集成示例

```cpp
#include "emv/emv_oda.hpp"

emv::CaPublicKey ca;
ca.rid = rid_from_aid;          // 5 字节 RID
ca.index = 0x8F;                // 8F 索引
ca.key = terminal_ca_public_key;

emv::OdaVerifier verifier(ca, rsa_recover_callback, hash_callback);

emv::UnpredictableNumberStore un_store(256);
un_store.issue(un, now_ms, 60'000 /* TTL */);

emv::OdaRequest request;
request.static_tlvs = all_read_record_and_certificate_tlvs;
request.generate_ac_tlvs = raw_generate_ac_response_tlvs;
request.record_static_data = record_level_static_bytes;  // 不含 9F4A 追加部分
request.pdol_data = actual_pdol_terminal_values;
request.cdol_data = actual_cdol1_terminal_values;
request.cdol2_data = {};                                  // 第二次 GENERATE AC 时才需要
request.unpredictable_number = un;
request.now_ms = now_ms;
request.today = emv::EmvDate{2026, 12};

emv::OdaPolicy policy;
policy.method = emv::OdaMethod::Cda;

auto result = verifier.verify(request, un_store, policy);
if (!result) {
    // result.status.code / result.status.message
}
```

`static_tlvs` 可拼接多个 READ RECORD 响应；库会对 `90`、`9F46`、`9F4B`、`9F26`、`5A` 等关键标签进行跨数据集唯一性检查，避免双视图。`record_static_data` 只传记录级静态数据，库按 `9F4A` 顺序追加以 `82` 为首的标签值后再校验 ICC 证书哈希。

## 证书链细节

- 发卡行证书恢复消息中，证书格式为 `02`，有效期字段为 BCD `MMYY`。`00..49` 映射到 `2000..2049`，`50..99` 映射到 `1950..1999`。
- 发卡行标识按 PAN 左起 3 到 8 位数字与右侧 `F` 填充匹配。
- ICC 证书中的 10 字节 PAN 与 `5A` 按右侧 `F` 填充匹配。
- 当证书中的模数字段容不下完整模数时，使用 `92`/`9F48` 余项拼接；完整模数时的 `BB` 尾填充也会被核验。
- 有效期以“包含到期月”为语义；本库不读取系统时间，由调用方传入交易日期，保证离线终端的可测试性与可审计性。

## UN 消费表

```cpp
un_store.issue(un, now_ms, ttl_ms);   // 终端发送前登记
auto result = verifier.verify(...);   // 内部 reserve，成功后 commit
```

- 表有固定容量，容量满时淘汰最老条目。
- 校验期间条目处于 reserved 状态，其他并发请求不能重复使用同一 UN。
- 任意校验失败都会回滚 reserved 状态；只有完整 ODA 成功后才标记 consumed。
- `now_ms` 由调用方提供，建议使用单调时钟并在进程重启后恢复必要的未消费 UN 状态（若业务要求跨重启防重放）。

## 测试覆盖

`tests/emv_oda_tests.cpp` 使用确定性集成夹具和测试侧 SHA-1 回调，覆盖：

- 合法 CA → Issuer → ICC 证书链与 CDA 交易通过；
- 重复 `90`/`9F46`/`9F4B`/`9F26`/`5A`、构造位冲突、非最短标签/长度、不定长和非法长度；
- AIP 声明 CDA 时 SDA 降级被拦截；
- `9F4A` 漏含 AIP `82` 被拦截；
- PDOL 输入变化导致交易哈希码不匹配；
- 证书恢复哈希损坏被拦截；
- UN 过期、响应不匹配、首次成功后的重放均被拦截。

## 非目标

本库不实现 RSA、哈希、随机数生成、证书吊销或联机授权；这些能力必须由宿主安全模块提供。库只处理 ISO/IEC 14443-4 上层 EMV 数据对象与 ODA 决策，不负责 APDU 传输。
