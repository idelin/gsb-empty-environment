# protvirt-sehdr-arb

面向大型机机密计算仿真宿主（s390x ProtVirt / Secure Execution 风格）的
可嵌入 **C++17 隔离仲裁库**。纯 C++ 标准库实现，无任何外部依赖；内置
AES-256-GCM 与 SHA-512，负责安全客户机头 `SEHDR` 的解析与核验，以及每个
4 KiB 物理帧的状态机管控。

> 本库是**仿真/仲裁逻辑**：线格式与校验规则为本库定义的 ProtVirt 仿真剖面，
> 用于宿主侧隔离仲裁、测试与教学，不替代真实 ultravisor/固件。

## 能力清单

- **内置密码学**：手写 SHA-512（FIPS 180-4）、AES-256（FIPS-197）与
  AES-256-GCM（NIST SP 800-38D，含 GHASH），全部经已知答案向量（KAT）
  与 OpenSSL/Node 参考实现比对验证。
- **SEHDR 头部核验**：魔数 `SEHDRL01`、版本、`header_len`、PCF/SCF 控制
  标志、保留位、密钥槽数组（最多 8 个 AES-256 槽）、12 字节初始 IV、
  64 位客户机物理地址窗口、载荷长度与 SHA-512 摘要；头部整体做
  AES-256-GCM 认证（空明文、头部区域为 AAD 的 GMAC 式标签）。
- **安全拒绝策略**：保留位/保留字段非零、非法槽标志、地址未按 4 KiB
  对齐、地址窗口倒置/越界、载荷长度非法、标签不符、`PCF_DEBUG` 未经宿主
  策略授权、头部 epoch 重放/回滚，均返回精确错误码且不污染仲裁状态。
- **页面状态机**：每个 4 KiB 帧在 `Host`（宿主态）、`Shared`（显式共享
  态）、`Secure`（安全加密态）、`Swapped`（换出密文态）之间按受控迁移表
  跃迁；宿主侧读写仅允许 `Host/Shared`，对未显式共享的 `Secure` 页一律
  拒绝。
- **页面绑定与代次**：导入/换入校验 GCM 标签，AAD 绑定
  `guest_id || GPA || generation || HPFN`，nonce 由初始 IV、GPA 帧号与
  代次派生；换入强制代次相等，阻断跨页替换、双次导入别名、同 GPA 双帧
  别名与旧换出记录回滚重放。
- **交付物**：公共头文件、源码、CMake、零依赖单元测试（27 个用例，
  CTest 注册）与一个可运行演示。

## 目录结构

```
include/protvirt/
  byte_io.hpp        字节跨度、大端编解码、常量时间比较、hex
  result.hpp         Result<T,E> / Status<E> 错误码
  sha512.hpp         SHA-512 流式接口
  aes_gcm.hpp        AES-256 与 AES-256-GCM
  sehdr.hpp          SEHDR 线格式、错误码、ReplayGuard、Verifier、Builder
  page_arbiter.hpp   FrameState/PageError、绑定协议、PageArbiter
src/                 上述模块的实现
tests/               迷你测试框架 + 密码学/SEHDR/仲裁器/端到端用例
examples/sehdr_demo.cpp  完整流程演示
CMakeLists.txt       静态库 protvirt_arb、protvirt_tests、protvirt_demo
```

## 构建与测试

要求 CMake ≥ 3.16 与支持 C++17 的编译器（Clang/GCC 均可）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/protvirt_demo        # 可选：交互式流程演示
```

也可不依赖 CMake 直接编译测试：

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude -Itests \
  tests/test_main.cpp tests/test_crypto.cpp tests/test_sehdr.cpp \
  tests/test_page_arbiter.cpp tests/test_e2e.cpp \
  src/sha512.cpp src/aes_gcm.cpp src/sehdr.cpp src/page_arbiter.cpp \
  -o /tmp/protvirt_tests && /tmp/protvirt_tests
```

库本身只使用标准库；线格式按大端编码，密码学实现不依赖宿主字节序，
可在 s390x（大端）与 x86/arm64（小端）上一致运行。

## SEHDR 线格式（v1，大端）

认证区域长度为 `header_len = 160 + slot_count*64`，其后追加 16 字节 GCM
标签：

| 偏移 | 大小 | 字段 | 约束 |
|---:|---:|---|---|
| 0 | 8 | `magic` | `0x53454844524c3031`（`"SEHDRL01"`） |
| 8 | 4 | `version` | `1` |
| 12 | 4 | `header_len` | 等于认证区域实际长度 |
| 16 | 4 | `pcf` | 仅低 4 位有效，其余保留必须为 0 |
| 20 | 4 | `scf` | 仅低 4 位有效，其余保留必须为 0 |
| 24 | 4 | `reserved` | 必须为 0 |
| 28 | 4 | `key_slot_count` | 1..8，且与 `header_len` 一致 |
| 32 | 8 | `guest_id` | 客户机身份 |
| 40 | 8 | `epoch` | 单调代次，重放守卫按 guest 跟踪 |
| 48 | 12 | `iv` | 初始 GCM IV / nonce 种子 |
| 60 | 4 | `page_shift` | `12`（4 KiB 帧） |
| 64 | 8 | `gpa_base` | 4 KiB 对齐 |
| 72 | 8 | `gpa_limit` | 4 KiB 对齐且 `> gpa_base` |
| 80 | 8 | `payload_offset` | `>= header_len + 16` |
| 88 | 8 | `payload_len` | 正且为 4096 的倍数 |
| 96 | 64 | `payload_sha512` | 密文载荷的 SHA-512 |
| 160+ | 64×n | 密钥槽 | `slot_id(u32)`、`flags(u32, 仅 bit0)`、`key[32]`、`reserved[24]=0` |
| `header_len` | 16 | `tag` | AES-256-GCM 标签（key=宿主头部密钥，nonce=`iv`，AAD=认证区域，空明文） |

标志位：

- PCF：`PCF_SECURE_BOOT(bit0)`、`PCF_SHARED_IO(bit1)`、
  `PCF_DEBUG(bit2，特权，需 VerifyPolicy::debug_authorized)`、
  `PCF_DUMP_ALLOWED(bit3)`。
- SCF：`SCF_FORCE_ENCRYPT(bit0)`、`SCF_NO_HOST_PLAIN(bit1)`、
  `SCF_DEBUG_AUTH(bit2)`、`SCF_ROLLBACK_GUARD(bit3)`。

## 页面状态机

```
                 import_page (标签+绑定+代次校验)
   Host ───────────────────────────────────────► Secure
    ▲                                               │  ▲
    │ release_frame（管理拆除，清别名）              │ share_page
    │                                               ▼  │ unshare_page
    └─────────────────────────────────────────── Shared
                                                    │
                          swap_out（Secure→Swapped，代次+1 重封）
                     Secure ───────────────────────────────► Swapped
                     ▲                                              │
                     └──────── swap_in（标签/AAD/代次全部校验）──────┘
```

- `Host`：宿主自有帧，`host_read/write` 可用（仿真宿主内存）。
- `Shared`：经 `share_page` 显式共享，宿主与客户机均可读写明文。
- `Secure`：安全加密态；仲裁器内保留安全明文副本，宿主侧
  `host_read/host_write` 返回 `HostAccessDenied`；仅 `guest_read/write`
  可用。
- `Swapped`：明文已清除，仅保留密文记录与标签；数据面访问返回
  `FrameNotResident`，须 `swap_in` 校验通过后回到 `Secure`。

非法跃迁（如对 `Host` 执行 `swap_out`、对 `Shared` 执行 `swap_out`、
重复 `share`、对 `Secure` 执行 `swap_in` 等）返回
`PageError::InvalidTransition`。

页面密码绑定：

- nonce：`nonce[0..4] = iv[0..4]`，`nonce[4..12] = be64(
  (gpa_frame_index & 0xffffffff) << 32 | (generation & 0xffffffff))`。
- AAD（32 字节）：域分隔 `GSBP` + `be64(guest_id)` + `be64(gpa)` +
  `be64(generation)` + `be32(hpfn)`。

因此把 A 页密文搬到 B 的 GPA/HPFN、或用旧代次记录换入，都会因标签或
代次不符被阻断。

## 最小用法

```cpp
#include "protvirt/sehdr.hpp"
#include "protvirt/page_arbiter.hpp"
using namespace protvirt;

Aes256KeyBytes hdr_key = /* 宿主预置 32B 头部密钥 */ {};
ReplayGuard guard;                         // 由宿主长期持有
SehdrVerifier verifier(hdr_key, guard);
VerifyPolicy policy;                       // 默认 debug_authorized=false
auto header = verifier.verify(blob, policy);   // blob = 区域 || 16B tag
if (!header.ok()) { /* sehdr_error_message(header.error()) */ }

PageArbiter arb(header.value(), /*host_frame_count=*/64);
// 对每个 4KiB 页面：
SealedPage sealed = seal_guest_page(header.value(), slot, hpfn, gpa, gen, plain);
PageImportRequest req{hpfn, guest_id, gpa, gen, slot_id,
                     ByteSpan(sealed.ciphertext), &sealed.tag};
arb.import_page(req);                      // 成功后帧进入 Secure
arb.host_read(hpfn, out);                  // -> HostAccessDenied
arb.share_page(hpfn);                     // 显式共享后宿主可读
SwapRecord rec = arb.swap_out(hpfn).value();
arb.swap_in(rec);                          // 代次/标签校验后恢复
```

## 测试覆盖

`protvirt_tests` 共 27 个用例，重点覆盖任务要求的三类攻击面：

- **头部篡改**：魔数/版本/长度/截断、标签字节与密钥/IV/GPA/摘要任意字节
  翻转 → `AuthTagMismatch`；保留位、保留字段、槽保留字节 →
  `ReservedBitsSet/BadSlotFlag`；调试标志越权 → `DebugUnauthorized`；
  重复/旧 epoch → `HeaderReplayed/StaleEpoch`；地址对齐与窗口；摘要篡改。
- **页状态越权**：非法跃迁表、未共享 Secure 页宿主读写拒绝、共享/取消
  共享、未知帧、载荷尺寸、guest/slot/对齐/边界校验。
- **换出页回滚拦截**：多代次换出/换入后重放旧 `SwapRecord` →
  `StaleGeneration`；篡改密文/标签/绑定 → `TagMismatch/SwapRecordMismatch`；
  跨页替换与双次导入/别名冲突 → `TagMismatch/FrameAlreadyBound/
  GuestAddressAlias`。
- **密码学 KAT**：SHA-512 空/`abc`/130B/1000B、流式等价、AES-256
  FIPS-197 向量、AES-256-GCM 空载荷/混合 AAD/4096B 页向量及篡改检测。

## 许可与依赖

仅依赖 C++17 标准库；无第三方代码、无网络/系统加密库链接。密码学实现为
本仓库自带，供仿真与验证使用。
