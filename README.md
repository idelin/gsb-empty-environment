# GSB — USB4 / Thunderbolt 拓扑安全核心库（C++17）

面向笔记本固件与内核态外设拓扑守护进程（Connection Manager）的嵌入式 C++17
核心库。纯标准库实现、零第三方依赖，覆盖：

- 64 位 Route String 拓扑路由校验（每 8 位一级下行端口，深度 0 为主机路由器，
  最大深度 6，高位未用字节必须为 0）；
- 二进制 DROM（Device ROM）头部解析与校验：魔数、版本、32 位 CRC-32C、
  128 位 UUID、长度边界与载荷边界，拒绝截断 / 越界 / CRC 不符；
- SL0–SL3 安全等级状态机与 PCIe 隧道授权仲裁（含祖先链授权约束）；
- SL2 Secure Connect：32 字节随机 Challenge + 32 字节设备密钥的
  HMAC-SHA256 双向质询，Nonce 绑定单次会话，抗跨设备 / 跨会话 / 跨热插拔重放；
- 容量 16 条的 Pre-boot ACL，以及 “IOMMU DMA 重映射未就绪 + 预引导/恢复窗口”
  强制闸门与 PCIe 适配器 HopID（8–15，保留 0）分配器；
- 热拔中间路由器时整棵子树的原子级联吊销（撤隧道、释放 HopID、作废质询）；
- S3/S4 睡眠唤醒后的安全窗口与重新仲裁；
- SL3 DisplayPort Only 对 PCIe 的硬阻断与 DP 路径放行。

## 目录结构

```
include/gsb/
  types.hpp      基础类型、Uuid、SecurityLevel、Error/Status/Result、RandomSource
  crc32c.hpp     CRC-32C（Castagnoli）流式实现
  crypto.hpp     纯 C++17 SHA-256 与 HMAC-SHA256、恒定时间比较、Hex
  route.hpp      Route String 编码/校验/父节点/祖先前缀
  drom.hpp       DROM v1 布局、解析校验、DromBuilder
  hopid.hpp      HopID 分配器（控制通道 0 保留，PCIe 区间 8–15）
  acl.hpp        Pre-boot ACL（容量 16）
  challenge.hpp  SL2 质询会话、转录绑定、双向 MAC
  manager.hpp    ConnectionManager 门面：拓扑/策略/仲裁/级联/电源
  gsb.hpp        总头文件
src/             对应实现（编译为静态库 gsb_core）
tests/           独立测试套件（内置极简框架，47 个用例，无第三方依赖）
  test_framework.hpp / test_main.cpp / test_helpers.hpp
  test_crypto.cpp        CRC-32C / SHA-256 / HMAC RFC 已知答案向量
  test_drom.cpp          DROM 篡改、截断、长度越界、载荷边界
  test_route.cpp         Route String 高位非法字节、空洞、祖先前缀
  test_policy.cpp        SL0/SL1、(Route,UUID) 批准、祖先未授权逃逸
  test_sl2.cpp           双向握手、错误密钥、同会话/新会话/跨设备重放
  test_hotplug.cpp        热拔级联吊销、HopID 释放、替换硬件 UUID、跨热插拔重放
  test_acl_hopid.cpp     ACL 容量、HopID 区间、预引导闸门、S3/S4 恢复
  test_sl3.cpp           SL3 阻断 PCIe 且放行 DisplayPort
CMakeLists.txt   CMake ≥ 3.16：gsb_core 静态库 + gsb_tests + ctest
Makefile         无 CMake 时的直接编译/测试入口
```

## 构建与测试

### 方式一：CMake + CTest（推荐）

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
# 或：cmake --build build --target check
```

预期：`100% tests passed`，测试可执行文件 `build/gsb_tests` 输出
`Summary: 47 passed, 0 failed, 47 total`。

> 在部分沙箱 macOS 镜像中 `/usr/bin/ar`、`/usr/bin/ranlib` 是会报
> “No developer tools were found” 的 xcode-select 垫片；`CMakeLists.txt`
> 会自动优先使用 `/Library/Developer/CommandLineTools/usr/bin` 下的真实工具。

### 方式二：直接 clang++ / Makefile

```sh
make test          # 等价于用 clang++ -std=c++17 -Wall -Wextra -Wpedantic 编译
./build/gsb_tests  # 直接运行
```

已在 Apple clang 21（arm64）下以 `-Wall -Wextra -Wpedantic` 零警告通过，
并使用 `-fsanitize=address,undefined` 跑完全部用例无诊断。

## 关键设计约定

### Route String（64 位）

字节 `i`（从最低位字节起）编码从深度 `i` 路由器下行的端口号；主机路由器
（深度 0）路由为 `0`。深度 `d` 的路由器占用字节 `0..d-1`，`d ≤ 6`，因此
`bits 48..63`（字节 6、7）必须严格为 0；前缀字节还必须连续非零，拒绝
`0x...010001` 这类中间空洞。祖先判定为低 `d(ancestor)*8` 位的前缀相等。

### DROM v1 头部（小端，固定 32 字节）

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 4 | 魔数 `DROM` |
| 4 | 2 | 版本（当前 1） |
| 6 | 2 | 头部长度（=32） |
| 8 | 4 | 镜像总长度 |
| 12 | 16 | 128 位设备 UUID |
| 28 | 4 | CRC-32C（计算时该字段按 4 个零字节处理，覆盖 `[0,28)` 与 `[32,total)`） |
| 32 | 2 | Vendor ID |
| 34 | 2 | Device ID |
| 36 | 1 | 设备名长度 N |
| 37 | N | 设备名 |

校验顺序：空指针/头部截断 → 魔数 → 版本 → 头长 → 总长度边界
（`total ≥ 32` 且 `total ≤ 提供缓冲区长度`）→ CRC-32C → 载荷长度边界。

### 安全等级仲裁

- `SL0`：DROM/路由合法即可自动建立 PCIe 隧道；仍受预引导闸门与拓扑祖先约束。
- `SL1`：必须存在针对**精确** `(RouteString, UUID)` 的宿主批准；且路由链上
  除主机根外的每个祖先都已有**活跃 PCIe 隧道**，否则子节点一律
  `AncestorNotAuthorized`（防止“祖先未授权、子设备逃逸”）。
- `SL2`：在 SL1 之上，`startSl2Challenge` 签发 16 字节单次 Nonce 与 32 字节
  主机 Challenge；设备回送 32 字节设备 Challenge 与
  `HMAC-SHA256(K_device, 域分隔标签 ‖ Nonce ‖ Ch ‖ Cd ‖ RouteLE64 ‖ UUID)`；
  主机恒定时间校验后签发反向 HMAC 供设备验证（双向）。会话完成即消费，
  同一响应重放返回 `ChallengeReplayed`；新会话 Nonce/Challenge 变化使旧证明
  失配；转录绑定身份使证明无法跨设备/跨路由提交。
- `SL3`：任何 `requestPcieTunnel` 直接返回 `Sl3PcieBlocked`，不分配 HopID；
  `requestDisplayPortPath` 正常放行。

### Pre-boot / 睡眠闸门与 HopID

当 `IOMMU 重映射未就绪 && (预引导窗口 || S3/S4 恢复窗口)` 时，隧道建立前
必须同时满足 `ACL.contains(route, uuid)` 与节点已完成 SL2；任何拒绝路径都
不会分配 HopID。每条 PCIe 隧道分配一对 HopID（设备侧 Upstream Adapter 与
主机侧 Downstream Adapter），均取自 `8..15`；`0` 永久保留给控制通道，分配器
保证不重复占用，热拔/睡眠时成对释放。

### 热拔出级联

`hotUnplug(root)` 先快照 `root` 及其全部后代路由，再在单个同步流程中：
撤销每条活跃隧道并释放 HopID、作废（删除）子树内全部质询会话、清除 DP 路径
与节点记录，返回 `UnplugReport`（被移除路由、撤销隧道数、释放 HopID 列表、
作废质询数）。显式批准记录按 `(RouteString, UUID)` 保留为策略；同端口替换
设备若 UUID 不同则批准不匹配，SL2 旧证明因 Nonce 失效也无法重放。

## 调用示例（节选）

```cpp
#include "gsb/gsb.hpp"
using namespace gsb;

ConnectionManager cm;                       // 可注入 RandomSource* 以便测试
cm.setSecurityLevel(SecurityLevel::SecureConnect);
cm.setPrebootWindow(true);
cm.setIommuRemappingReady(false);
cm.prebootAcl().add(route, uuid);            // 容量 16
cm.registerDeviceKey(uuid, key32);

auto attached = cm.attachRouter(drom_bytes, drom_len, route); // 先校验 DROM/路由
cm.approve(route, uuid);                    // SL1 显式批准
auto chal = cm.startSl2Challenge(route);    // SL2：把 nonce/hostChallenge 发给设备
// 设备用 32 字节密钥计算 deviceResponseMac(...) 后：
cm.submitSl2DeviceResponse(chal->session_id, device_challenge, mac);
cm.confirmSl2Mutual(chal->session_id);      // 双向验证完成

Status st = cm.requestPcieTunnel(route);    // 统一仲裁 + HopID 分配
if (!st.ok()) { /* st.error() 给出具体拒绝原因 */ }

cm.hotUnplug(dock_route);                   // 级联吊销整棵子树
```

## 需求与测试对照

| 任务要求 | 覆盖用例 |
| --- | --- |
| DROM 篡改拦截（CRC/截断/越界） | `drom_tampered_*`、`drom_truncated_*`、`drom_declared_length_beyond_buffer_rejected`、`drom_payload_length_crosses_boundary_rejected` |
| Route String 非法高位字节 | `route_illegal_high_bytes_strictly_rejected`、`route_non_contiguous_port_bytes_rejected` |
| 祖先未授权时子设备逃逸 | `sl1_child_escape_blocked_when_ancestor_unauthorized`、`sl1_three_level_chain_enforces_top_down_authorization` |
| SL2 质询重放 | `sl2_completed_session_rejects_response_replay`、`sl2_captured_response_cannot_be_replayed_in_new_session`、`sl2_proof_cannot_cross_devices_or_routes`、`hotplug_invalidates_sl2_sessions_and_blocks_captured_replay` |
| 热拔出级联吊销 | `hot_unplug_intermediate_router_cascades_full_subtree_revocation`、`hot_unplug_leaf_revokes_only_that_leaf_tunnel`、`hotplug_replacement_with_different_uuid_cannot_reuse_approval` |
| SL3 强制阻断 | `sl3_hard_blocks_pcie_tunnel_but_allows_displayport_path`、`sl3_blocks_pcie_at_every_depth_including_descendants` |
| ACL ≤16 与 IOMMU/预引导闸门 | `preboot_acl_capacity_is_exactly_16`、`preboot_iommu_gate_requires_both_acl_and_completed_sl2`、`s3_and_s4_resume_rearm_acl_sl2_gate_and_release_hops` |
| HopID 8–15 / 保留 0 / 不重复 | `hopid_pool_reserves_zero_and_enforces_8_to_15` |
| 内置密码学正确性 | `crc32c_known_answer_and_streaming`、`sha256_known_answer_vectors`、`hmac_sha256_rfc4231_vectors` |

## 附：原始任务书

笔记本电脑固件与内核态外设拓扑守护进程在接入外部雷电扩展坞时，面临恶意 PCIe
外设利用 DMA 通道窃取内存或伪造拓扑路由的威胁。本组件作为嵌入式 C++17 核心库
直接被宿主连接管理器（Connection Manager）调用，按 USB4 v1.0 与 Thunderbolt 3/4
安全架构实现设备拓扑路由校验、安全等级（SL0–SL3）状态机与 PCIe 隧道授权仲裁。
每台路由器由 64 位 Route String（每 8 位编码一级下行端口号，深度 0 为主机路由器，
最大深度 6，高位未用字节必须严格为 0）唯一标识，并携带二进制 DROM（Device ROM）
镜像。库需首先解析并校验 DROM 头部（含 32 位 CRC-32C 校验和、版本号、128 位设备
UUID 与长度边界），拒绝长度截断、尾部越界或 CRC 不符的畸形 DROM。其次，落实四档
安全等级策略：`SL0`（None）允许自动建立 PCIe 隧道；`SL1`（User Authorization）
要求宿主针对特定 `(RouteString, UUID)` 显式批准，且仅能为已批准且其全部祖先路由器
均已通过 PCIe 授权的节点开启隧道；`SL2`（Secure Connect）在 `SL1` 基础上强制执行
32 字节随机 Challenge 与 32 字节设备密钥的 HMAC-SHA256（需内置纯标准库实现）双向
质询验证，且每个 Challenge 绑定单次会话 Nonce 严禁跨设备或跨热插拔重放；`SL3`
（DisplayPort Only）彻底拒绝任何 PCIe 隧道创建请求，仅放行 DisplayPort 适配器路径。
此外，针对开机预引导阶段与睡眠唤醒（S3/S4）恢复场景，支持容量上限 16 条的
Pre-boot ACL 白名单，同时强制规则：若宿主声明 IOMMU DMA 重映射尚未就绪且当前处于
预引导窗口，任何不在 ACL 内或未完成 `SL2` 验证的外设均禁止分配 PCIe 上行/下行适配器
HopID（有效区间 8–15，严禁与控制通道 HopID 0 冲突或被重复占用）。热拔出任一中间
路由器时，必须原子撤销其整棵子树上所有已激活的 PCIe 隧道、释放 HopID 并作废尚未
完成的质询状态，防止攻击者在同端口热替换恶意硬件复用旧授权。使用 C++17 编写且不
引入第三方依赖，提供独立测试套件验证 DROM 篡改拦截、Route String 非法高位字节、
祖先未授权时子设备逃逸、`SL2` 质询重放、热拔出级联吊销以及 `SL3` 强制阻断。
