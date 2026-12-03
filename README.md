# DLMS/COSEM HLS-GMAC 认证核验库

零第三方依赖的 C++17 静态库，用于能源计量宿主离线验签 DLMS/COSEM
(IEC 62056) 应用关联和全局保护 APDU。实现覆盖：

- ASN.1 BER 解析/编码，拒绝不定长、过长、带前导零以及短值使用长格式的
  非规范长度；OID 子标识符同样按规范检查。
- AARQ (`0x60`) / AARE (`0x61`) 解析和构造，强制
  `LN_referencing_with_ciphering` (`2.16.756.5.8.1.1.3`)、HLS-GMAC
  Mechanism 5 (`2.16.756.5.8.2.5`)、8 字节双向 System Title 和 8–64 字节
  `CtoS`/`StoC`。明文 LN 上下文返回 `PlaintextContextDowngrade`。
- 全局保护帧 Security Header（1 字节 Security Control、4 字节大端 IC）、
  载荷、12 字节 GMAC Tag；覆盖 `glo_initiateRequest`、`glo_actionRequest`
  等 DLMS 全局保护 APDU。
- 构造 12 字节 GCM IV = `Sender System Title || IC`，AAD = `SC || AK`，
  并调用调用方注入的 AES-GCM 解密/验签回调。
- 四步 HLS-GMAC 状态机。Pass 3/Pass 4 的证明输入为
  `SC || IC || Challenge`，GMAC 回调返回 12 字节标签后做常量时间比较。
- 按 `(Sender Title, Receiver Title, Suite)` 分别维护双向 32 位单调 IC；
  重复、倒退和 `0xFFFFFFFF` 饱和均被拒绝。IC 在载荷验签及业务准入成功后
  才提交，并通过 `InvocationCounterStore` 持久化。
- 双向 Pass 3/Pass 4 均完成前，除初始化帧和显式认证交换帧外的保护
  OBIS 写/动作请求一律返回 `ServiceNotAllowedBeforeAuthentication`。
- 策略要求认证+加密时，仅带认证位的 `0x10` 安全控制会被
  `SecurityPolicyViolation` 拦截。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

单元测试使用确定性的测试密码回调，只验证协议绑定、状态机、持久化 IC
和标签比较逻辑，不把测试替身当作生产密码实现。生产部署必须注入经过
审计的 AES-GCM/GMAC 实现，并将 `encryption_key`/`authentication_key`
安全保存在宿主密钥存储中。

## 最小接入示例

```cpp
#include "dlms/auth.hpp"

using namespace dlms::auth;

SessionConfig cfg;
cfg.role = SessionRole::Server;                 // 电表/网关侧
cfg.client_system_title = client_title;
cfg.server_system_title = meter_title;
cfg.suite = SecuritySuite::Suite0;
cfg.encryption_key = encryption_key;            // 16 字节，Suite 0/1
cfg.authentication_key = authentication_key;    // AK，AAD = SC || AK
cfg.open_gcm = my_aes_gcm_open;                 // 校验 tag 并返回明文
cfg.compute_gmac = my_gmac_compute;             // 返回 12 字节 GMAC
cfg.counter_store = std::make_shared<FileInvocationCounterStore>(ic_path);

HlsGmacSession session(cfg);

// Pass 1/2：校验 AARQ，生成 AARE（由宿主提供 StoC）。
auto aare = session.accept_client_aarq(aarq_wire, sto_c);

// 之后接收 Pass 3 的 f(StoC)。宿主先从已验签的认证交换帧中取出标签，
// 再将该帧的 SC、IC 一并绑定到标签校验和持久化 IC。
auto check = session.accept_client_pass3(f_stoc, raw_sc, frame_ic);
auto f_ctos = session.create_server_pass4(raw_sc_for_pass4, pass4_ic);

// 仅在 is_authenticated() 为真后按策略放行保护 OBIS 动作。
auto action = session.accept_protected_frame(glo_frame, Direction::ClientToServer);
```

客户端侧使用 `create_client_aarq`、`accept_server_aare`、
`create_client_pass3`、`accept_server_pass4`。所有接口以 `Result<T>` /
`Status` 返回显式错误码，调用方不得把错误降级为“继续访问”。
