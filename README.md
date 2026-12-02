# LMP 安全核验库（C++17，零外部依赖）

面向 OTN/WDM GMPLS 控制器的可嵌入 LMP（RFC 4204）协议核验库。库内自实现
SHA-256 / HMAC-SHA256、严格线协议解析、控制通道保活状态机（RFC 4204 §12.4
跳零回绕加固）以及链路验证安全边界（BeginVerify/Test/LinkSummary），用于
阻断伪造 `CCDown`、HMAC 篡改、Hello 序号重放/倒退、跨 TE 链路 `Verify_ID`
冒用与非法光纤映射注入。

编译要求：`-std=c++17 -Wall -Wextra -Wconversion -Werror` 下零告警
（已用 Apple Clang 21 与 CMake/Make 两条构建路径验证）。仅依赖 C++17 标准库。

## 目录结构

```
include/lmp/
  sha256.hpp            # SHA-256 与 HMAC-SHA256（RFC 4231 向量自测）
  wire.hpp              # 12 字节公共头 / 4 字节对象解析与 MessageBuilder
  auth.hpp              # Class 250 完整性认证对象：Key ID + 32B HMAC
  control_channel.hpp   # 通道绑定、Hello 跳零序列环形窗口、MESSAGE_ID 单调守卫
  verify.hpp            # TE 链路登记、Verify_ID 分配、Test/LinkSummary 核验
  controller.hpp        # 统一收包入口 LmpController（解析→认证→绑定→状态机→签名应答）
  lmp.hpp               #  umbrella 头
src/                    # 上述模块实现
tests/test_lmp.cpp      # 19 个离线测试用例 / 284 项断言（自带迷你测试框架）
CMakeLists.txt          # 构建静态库 lmpverify + 测试 lmp_tests + ctest
Makefile                # 无 cmake 环境的等价构建（同一组严格告警旗标）
```

## 构建与测试

CMake（推荐）：

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
# 或：cmake --build build --target check
```

Make（直接使用严格旗标编译全部 TU 并运行测试）：

```sh
make test
```

直接编译测试（等价于任务要求的旗标）：

```sh
clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude \
  tests/test_lmp.cpp src/sha256.cpp src/wire.cpp src/auth.cpp \
  src/control_channel.cpp src/verify.cpp src/controller.cpp \
  -o lmp_tests && ./lmp_tests
```

测试全部离线、确定性（逻辑时钟由调用方以 `now_ms` 注入，不调用墙钟/网络）。

## 线协议方言

### 12 字节 LMP 公共头（大端）

| 偏移 | 长度 | 字段 | 校验规则 |
| --- | --- | --- | --- |
| 0 | 1 | Version(高 4 位)=1 / Reserved(低 4 位)=0 | 非 1 拒绝 `BadVersion`（解析器同时兼容 packed 全字节 Version=0x01 编码） |
| 1 | 1 | Flags | `0x80=LMP_Restart(R)`，`0x40=CCDown(C)` |
| 2 | 2 | Msg Type | 接受 1..15；任务覆盖值 Config=1/ConfigAck=2/ConfigNack=3/Hello=4/BeginVerify=5/BeginVerifyAck=6/EndVerify=8/Test=10/TestStatusSuccess=11/LinkSummary=13 |
| 4 | 2 | LMP Length | 含 12 字节头的整包长度；`>=12`、4 字节对齐、`<= 实际收包长度` |
| 6 | 2 | Reserved | 发送置 0，解析保留 |
| 8 | 4 | Reserved | 发送置 0，解析保留 |

### 4 字节对齐对象头

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 1 | `N` 协商位（bit7）+ C-Type（bit0..6） |
| 1 | 1 | Class-Num |
| 2 | 2 | Object Length（含 4 字节对象头，必须 `>=4` 且 4 对齐，不得越过 LMP Length） |

支持的对象（Class 号对齐 IANA LMP 注册表）：

| 对象 | Class | C-Type / 载荷 |
| --- | --- | --- |
| `CC_ID` | 1 | 1=Local CC_ID(u32，发送方自身)，2=Remote CC_ID(u32，回显)；对象长 8 |
| `NODE_ID` | 2 | 1=IPv4/u32 Node ID（长 8），2=IPv6 16B（长 20） |
| `MESSAGE_ID` / `MESSAGE_ID_ACK` | 5 | C-Type 1=请求、2=应答，各带 u32 Message ID |
| `CONFIG` | 6 | C-Type 1，12B 参数块（Hello/Dead/Verify 间隔） |
| `HELLO` | 7 | C-Type 1：u32 `TxSeqNum` + u32 `RcvSeqNum`（长 12） |
| `BEGIN_VERIFY` | 8 | C-Type 1：u16 `Verify_Interval` + u16 `Number_of_Data_Links`（+4B 保留） |
| `VERIFY_ID` | 10 | C-Type 1：u32 Verify ID |
| `TE_LINK` | 11 | C-Type 1/3：u32 Local Link ID + u32 Remote Link ID；C-Type 2 为 IPv6 |
| `DATA_LINK` | 12 | C-Type 1：u32 Local Interface ID + u32 Remote Interface ID |
| `INTERFACE_ID` | 4 | 解析 IPv4/Unnumbered 本地/远端接口（C-Type 1/2/5/6） |
| 完整性认证（自定义） | **250** | C-Type 1：u32 Key ID + 32B HMAC-SHA256 摘要，对象长 40 |

### 认证构造

对 **LMP Length 覆盖的整段报文**计算 HMAC-SHA256；计算前在工作副本中把
AUTH 对象内 32 字节摘要区清零（`AuthKeyStore::computeDigest` 与
`AuthKeyStore::sign/verify` 均如此）。校验使用恒定时间比较。未携带 AUTH、
Key ID 未预置或摘要不匹配的报文在进入任何状态机之前即被丢弃。

## 安全状态机

### 控制通道 `ControlChannel` / `ControlChannelRegistry`

- 每个通道预登记绑定 `ChannelBinding{local_cc_id, remote_cc_id, authorized_node_id, auth_key_id, ...}`。
- 收包身份匹配严格按 `报文 CC_ID(Local) == binding.remote_cc_id` 且
  `报文 NODE_ID == binding.authorized_node_id`；若携带回显 CC_ID(Remote)，
  还必须等于 `binding.local_cc_id`。
- `HelloSeqWindow`：
  - 发送侧 `advanceTx`：`0xFFFFFFFF -> 1`，其余 `x -> x+1`，永不产生 0；
    可用 `takeTx()` 维护发送序号。
  - 接收侧把序号映射到大小 `2^32-1` 的环（`index(seq)=seq-1`），
    前向距离 `d`：`d==0` 为重放；`1<=d<=window` 接受；环后半区的大距离
    判为倒退；超窗前跳判为 `OutsideWindow`；`seq==0` 直接 `ZeroTxSeq`。
    被拒序号不更新基线。
- `MESSAGE_ID` 守卫 `acceptMessageId`：Config/LinkSummary 请求的 Message ID
  必须非 0 且严格大于该通道上一次值，重放/回滚拒绝。
- CCDown 仅在 HMAC 通过且三元组匹配后由 `onHello` 受理：置 `CcState::Down`；
  合法无 CCDown 的 Hello 恢复 `Up`；`evaluateLiveness(now_ms)` 按协商后的
  HelloDeadInterval 做逻辑时钟超时迁移。
- 除 Config 外的请求要求通道已完成 Config 协商（非 `Init`）。

### 链路验证 `VerifyManager`

- `registerTeLink` 登记合法 TE 链路：归属对端 NODE_ID、数据链路上限
  `max_data_links`、可选接口白名单、窗口超时。
- `openWindow`（处理已认证 BeginVerify）：TE 必须已登记且归属对端匹配；
  `Number_of_Data_Links` 非 0 且不超过登记容量；同一 TE 同时只允许一个活跃
  窗口；分配进程内单调、永不复用的唯一 `Verify_ID`，窗口记录本轮上限。
- `acceptTest`：`Verify_ID` 必须存在且窗口活跃（含超时判定）；窗口归属
  NODE_ID 必须等于报文对端；Test 携带的 TE_LINK 必须与窗口 TE 一致；
  接口 ID 必须在白名单内；新出现的不同接口数达到 `Number_of_Data_Links`
  上限后再注入即 `TooManyDataLinks`（同接口重传不计数）。
- `checkLinkSummary`：核对 VERIFY_ID/NODE_ID/TE_LINK 一致、声称 DATA_LINK
  数量不超过上限，且每个接口都在本轮 Test 已观测集合中；任一未验证即
  `UnverifiedDataLink` 并返回缺失列表。通过后窗口进入 `SummaryChecked`。
- `closeWindow`（EndVerify）与 `expireWindows`（逻辑时钟）收尾。

### 统一入口 `LmpController`

`ProcessOutcome LmpController::process(const uint8_t*, size_t, uint64_t now_ms)`
流水线：结构解析 → AUTH 存在/Key 预置/HMAC 校验 → CC_ID+NODE_ID 严格绑定 →
类型分发（Config/Hello/BeginVerify/Test/LinkSummary/EndVerify）→ 状态机核验 →
构造并用同一 Key 签名应答（ConfigAck/BeginVerifyAck/TestStatusSuccess/
LinkSummaryAck/EndVerifyAck）。Hello 与所有认证失败报文不产生应答；任何拒绝
都不修改通道/验证状态。

## 测试覆盖（`tests/test_lmp.cpp`）

- SHA-256 标准向量、HMAC-SHA256 RFC 4231 向量、摘要区清零等价性。
- 全对象编解码往返；畸形头/长度对齐/越界/未知类型/对象长度与溢出/对象体过短。
- Hello `TxSeqNum=0` 端到端拒绝且不移动基线；`0xFFFFFFFF -> 1` 跳零回绕
  （发送生成器 48 步无 0、接收环跨环接受/倒退拒绝）。
- 环窗口重放、倒退、超窗、重复序号判定。
- 完整闭环：Config→ConfigAck（MESSAGE_ID=1）→ Hello×2 →
  BeginVerify→BeginVerifyAck（Verify_ID=1）→ Test×2→TestStatusSuccess →
  LinkSummary（ID=2，3001/3002 均已测）→LinkSummaryAck→EndVerify→EndVerifyAck，
  并逐包校验应答 HMAC。
- 伪造 CCDown 三种形态拦截：无 AUTH、错误 HMAC 占位、合法 HMAC 但
  NODE_ID/CC_ID 属于未绑定对端；正向验证合法 CCDown 置 Down、合法 Hello 恢复 Up；
  逻辑时钟死区间超时。
- HMAC 篡改（保护对象字节翻转、摘要字节翻转）、未知 Key ID、异密钥验签失败；
  篡改后 Message ID 不提交。
- Config MESSAGE_ID 重放/0/同 ID/递增放行。
- BeginVerify 未登记 TE、超容量、跨对端 TE 授权拒绝。
- 跨 TE 冒用 `Verify_ID`（Test 声称另一 TE）、无 TE 对象时命中接口白名单、
  超过 `Number_of_Data_Links` 注入第三个接口、同接口重传允许、跨对端
  `Verify_ID` 冒用、未知 Verify_ID、非白名单接口。
- LinkSummary 声称未测 DATA_LINK 拒绝（含缺失 ID 明细）、更正后单调新 ID 放行；
  Summary 数量超 cap 拒绝；验证窗口逻辑时钟过期。

运行 `./build/lmp_tests`（或 `make test` / `ctest`）应输出
`284 checks, 0 failures across 19 cases`。

## 嵌入说明

- 库为静态目标 `lmpverify`，公开头仅依赖 C++17 标准库；把 `include/` 加入
  包含路径并编译 `src/*.cpp` 即可嵌入。
- 时间全部以 `uint64_t now_ms` 显式传入，便于在控制器主循环中接入单调时钟，
  也便于离线确定性测试。
- 密钥供给（`AuthKeyStore::addKey`）、通道绑定与 TE 登记由集成方在启动时
  按本地配置完成；库不做网络 I/O、不分配线程。

最小收包循环示例：

```cpp
#include "lmp/lmp.hpp"

int main() {
    lmp::LmpController ctrl;
    ctrl.setLocalNodeId(1001);
    ctrl.keys().addKey(1, /*32-byte HMAC key*/ secret);
    ctrl.addChannelBinding(lmp::ChannelBinding{
        /*local_cc_id=*/100, /*remote_cc_id=*/200,
        /*authorized_node_id=*/2001, /*auth_key_id=*/1});
    ctrl.registerTeLink(lmp::TeLinkRegistration{
        5001, 2001, /*max_data_links=*/8,
        {3001, 3002}, /*window_timeout_ms=*/60000});

    // datagram/len 来自 OTN 控制器的 LMP 收包路径；now_ms 为单调毫秒时钟。
    lmp::ProcessOutcome out = ctrl.process(datagram, len, now_ms);
    if (!out.accepted) {
        // out.reason / out.detail 给出 HMAC 失败、重放、跨 TE 冒用等原因；
        // 状态机未发生任何变更，直接丢弃并计数/告警即可。
        return 0;
    }
    if (!out.response.empty()) {
        sendLmp(out.response); // 已签名的 ConfigAck/BeginVerifyAck/...
    }
    return 0;
}
```

构造对端报文可使用 `lmp::wire::MessageBuilder`（见 `tests/test_lmp.cpp` 中
`PeerKit` 的完整用法），其 `addAuthPlaceholder(key_id)` 后调用
`AuthKeyStore::sign(packet, key_id)` 即完成摘要区清零与 HMAC-SHA256 填充。
