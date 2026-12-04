# nvme-dhchap — NVMe-oF DH-HMAC-CHAP 协议解析与双向互认核验库

纯 C++17 标准库实现、**零外部依赖**的 NVMe over Fabrics DH-HMAC-CHAP
（NVM Express Base Specification 2.0c，§8.13 带内认证）消息编解码与
双向认证状态机。面向存储控制器认证网关嵌入集成，同时提供主机侧参考
状态机与可独立运行的软件密码学后端。

## 能力概览

- **小端线格式解码/编码**：`auth_type == 0x01` 的全部七类载荷
  `AUTH_Negotiate(0x00)`、`AUTH_Challenge(0x01)`、`AUTH_Reply(0x02)`、
  `AUTH_Success1(0x03)`、`AUTH_Success2(0x04)`、`AUTH_Failure1(0x05)`、
  `AUTH_Failure2(0x06)`，以及 `t_id`（LE u16）、`seqnum`（LE u32）与
  保留零位校验。
- **Negotiate 描述符严格解析**：固定 64 字节 DH-HMAC-CHAP 描述符
  （`authid=0x01`、`halen`/`dhlen`、`hash_id_list[30]`、
  `dhg_id_list[30]`）；哈希标识 `SHA-256/384/512 = 1/2/3`，DH 组
  `NULL/ffdhe2048/3072/4096/6144/8192 = 0..5`。拦截未知/重复条目、
  截断、保留位非零、描述符长度越界。
- **降级与策略**：`Policy` 控制允许的哈希下限与 DH 组白名单；安全默认
  `allow_null_dh=false`，仅提议 `NULL` 组的 Negotiate 直接返回
  `NullDhForbidden`，阻断 DH 组降级；可配置拒绝弱哈希（如仅 SHA-256
  而要求 SHA-384+）。
- **密码核验（回调 seam）**：核验核心只依赖 `CryptoProvider` 抽象
  （`hash` / `hmac` / `dh_generate` / `dh_shared` / `random_bytes`），
  可接入宿主 OpenSSL、Linux KPP（`ffdhe2048(dh)` 等）或硬件密码模块；
  另附纯 C++17 软件实现 `SoftwareCryptoProvider`（SHA-256/384/512、
  RFC2104 HMAC、自研大整数 FFDHE 模幂）。
- **增强质询与响应构造**：非 NULL DH 时先算共享秘密 `dhv`，再算
  `C_a = H(C || dhv)`（NULL 组 `C_a = C`）；响应报文严格按
  `M = C_a || t_id(LE16) || SC_C(u8) || SEQNUM(LE32) || NQN_host ||
  NQN_controller || Direction(u8)` 拼接，`R = HMAC-K(M)`，并以
  常量时间比较。方向标签 `HostToController=0x00`（R）与
  `ControllerToHost=0x01`（R2）显式隔离双端方向，配合 `C2 != C1`
  根除反射攻击。
- **事务状态机**：`ControllerAuthSession`（网关侧）与
  `HostAuthSession`（发起方/参考对端，含 R2 核验）强制
  `NEGOTIATE -> CHALLENGE -> REPLY -> SUCCESS1 -> SUCCESS2` 顺序、
  `t_id` 全报文绑定、`seqnum` 严格递增防重放、`sc_c` 贯穿同一事务；
  强制双向策略下要求 Reply `cvalid==1` 且 `C2 != C1`，主机侧核验
  Success1 `rvalid==1` 的 R2 通过后才发出 Success2。

## 目录结构

```
include/nvme_dhchap/nvme_dhchap.hpp   公共 API（类型、编解码、回调、状态机）
src/nvme_dhchap.cpp                   线格式编解码、转录、策略、两个状态机
src/crypto_sha.{hpp,cpp}              SHA-256/384/512 与 HMAC（纯 C++）
src/bigint.{hpp,cpp}                  大整数 + Knuth-D 除法 + 模幂
src/ffdhe_params.hpp                  软件 DH 后端参数表（生成）
src/software_crypto.cpp               CryptoProvider 的软件实现 + 回调适配器
tests/test_framework.hpp              零依赖轻量测试框架
tests/test_crypto.cpp                 SHA/HMAC KAT、BigInt↔OpenSSL DH 向量、
                                      完整转录向量（Node/OpenSSL 独立预言机）
tests/test_codec.cpp                  线格式偏移、往返、畸形/截断、策略选择
tests/test_session.cpp                双向互认与全部攻击/重放场景
tests/reference_vectors.hpp           由 tools/gen_vectors.js 生成的已知答案向量
examples/basic_flow.cpp               完整双向握手演示（同时是 ctest 冒烟用例）
tools/gen_vectors.js                  用 Node 内置 OpenSSL 生成测试向量
tools/check_sha512_k.js               校验 SHA-512 轮常量（立方根分数）
tools/verify_vectors.js               用 OpenSSL 复核 DH 向量内部一致性
CMakeLists.txt                        静态库 + 测试 + 示例 + CTest + install
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（clang/gcc/AppleClang）。

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

# 仅运行单元测试二进制
./build/nvme_dhchap_tests

# 运行端到端示例
./build/nvme_dhchap_basic_flow
```

默认构建 `nvme_dhchap` 静态库、`nvme_dhchap_tests`（26 个用例 /
370+ 断言）与 `nvme_dhchap_basic_flow`，并注册 3 个 CTest：单元测试、
示例、以及（检测到 `node` 时）向量再生成。可通过
`-DNVME_DHCHAP_BUILD_TESTS=OFF` / `-DNVME_DHCHAP_BUILD_EXAMPLES=OFF`
关闭。库目标 `nvme_dhchap` 的 `include/` 为 PUBLIC 包含目录，可直接
`target_link_libraries(your_gateway PRIVATE nvme_dhchap)` 或
`add_subdirectory(nvme-dhchap)` 集成。

测试向量由 `tools/gen_vectors.js` 借助 Node 内置 OpenSSL 生成
（SHA-2 标准 KAT、RFC 4231 HMAC、五组 2048–8192 位 DH 模幂向量、
以及一组固定输入的完整 R/R2 转录向量），C++ 实现与该独立预言机逐字节
比对；重新生成：

```bash
node tools/gen_vectors.js tests/reference_vectors.hpp
node tools/verify_vectors.js
```

## 快速使用（控制器网关侧）

```cpp
#include "nvme_dhchap/nvme_dhchap.hpp"
using namespace nvme_dhchap;

SoftwareCryptoProvider crypto;                 // 或注入宿主 CryptoProvider
ControllerConfig cfg;
cfg.nqns = {"nqn.2014-08.org.nvmexpress:uuid:host-1",
            "nqn.2026-12.example:ctrl-0"};
cfg.policy.require_mutual = true;              // 强制双向认证
ControllerAuthSession session(crypto, cfg);

auto challenge = session.on_negotiate(negotiate_bytes);  // -> AUTH_Challenge
auto success1  = session.on_reply(reply_bytes, host_psk, ctrl_psk); // -> Success1(R2)
auto status    = session.on_success2(success2_bytes);   // -> Authenticated
```

接入宿主密码学时实现 `CryptoProvider`（或用 `CallbackCryptoProvider`
包装 `std::function` 回调），把哈希/HMAC/FFDHE 共享秘密交给网关已有的
OpenSSL / KPP / 安全芯片；协议解析、转录拼接、常量时间比对与状态机
全部由本库完成。

## 安全场景与测试覆盖

`tests/test_session.cpp` 与 `tests/test_codec.cpp` 覆盖任务要求的全部
攻击面：

| 威胁 / 要求 |  enforcement 位置 | 测试用例 |
| --- | --- | --- |
| 双向互认完整流程 | 两个状态机 + R/R2 核验 | `complete bidirectional mutual authentication succeeds` |
| NULL DH 降级 | `Policy::allow_null_dh=false` + `select_algorithms` | `NULL DH downgrade ... blocked`；`NULL DH completes when ... permitted` |
| 未知/重复/截断描述符 | 严格解析器 | `negotiate parser rejects malformed ...` |
| 反射攻击（C2=C1） | Reply 校验 `c2 != c1` | `reflection attack reusing C1 as C2 is rejected` |
| NQN 错配 | 转录绑定双端 NQN | `NQN mismatch invalidates the host response` |
| SC_C 混淆 | sc_c 进入 R/R2 转录且事务内一致 | `SC_C domain binding failure ...` |
| 缺失 `cvalid` 跳步 | 强制双向策略 | `missing cvalid skips ... is blocked`（含单向策略对照） |
| 缺失/伪造 `rvalid`/R2 | 主机侧 Success1 核验 | `host verifies R2 and rejects tampered or missing rvalid` |
| `t_id` 篡改/跨事务 | 每报文绑定 `tid_` | `t_id tampering ...`、跨会话重放 |
| `seqnum` 重放 | `require_seqnum_increase` | `seqnum replay with equal or stale sequence` |
| 重复/乱序报文 | 状态机阶段守卫 + 终态 | `duplicate and out-of-order messages ...` |
| 密码原语正确性 | OpenSSL 独立向量 | `sha* known-answer`、`hmac RFC4231`、`bigint ... matches OpenSSL`、`full ... transcript matches OpenSSL` |

所有 HMAC 比对均经 `constant_time_equal` 逐字节累积比较；任何解析或
核验失败都会把会话置为 `Failed` 并返回稳定的 `Error` 码，网关可据此
发送 `AUTH_Failure1/2`（`build_failure` 提供构造器与 1–7 失败原因码）。

## 说明与边界

- 线格式偏移与字段宽度对照 NVMe Base 2.0c / SPDK `nvmf_spec.h` 与
  Linux `drivers/nvme` 实现核对：公共头 8 字节、
  Challenge/Reply/Success1 固定头 16 字节、描述符 64 字节；
  `t_id` 为 LE u16、`seqnum` 为 LE u32；Challenge 载荷顺序
  `C1[hl] || DHv_c[dhvlen]`，Reply 为 `R[hl] || DHv_h[dhvlen] || C2[hl]`。
- `SC_C` 的安全通道拼接值（0x00–0x03）会被解析并绑定进转录，但
  TLS/安全通道密钥派生本身不在本库范围内；需要时通过回调/外层通道处理。
- 内置 `SoftwareCryptoProvider` 的 FFDHE 模幂引擎为零依赖参考实现，
  参数表使用与 NVMe 组同尺寸（2048/3072/4096/6144/8192 位、g=2）的
  标准有限域素数，并已通过与 OpenSSL 的逐向量比对；生产环境与真实
  NVMe 对端互通时，建议通过 `CryptoProvider` 注入宿主的 RFC 7919
  FFDHE（如 Linux `ffdhe2048(dh)` KPP 或 OpenSSL 命名组）实现。
- 库本身不做网络 I/O 与密钥存储：PSK（`DHHC-1:` 密钥解码/保管）、
  NQN 注册表与传输收发由集成方负责。
