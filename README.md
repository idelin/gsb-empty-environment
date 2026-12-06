战术数据链标准 Link 16（MIL-STD-6016 / STANAG 5516）采用传输层与报文层双层加密变量（`CVLL`）轮换机制，结合 `Epoch`/`Frame`/`Slot` 三级时隙编号与 J 系列消息完整性标签，抵御高对抗射频链路上的报文重放、跨周期伪造注入与会话降级。借助纯 C++17 标准库开发可嵌入战术数传终端协议栈的 Link 16 安全引擎，由时隙帧解封与净荷调度模块调用，核心涵盖双层密钥变量生命周期切换、三级时隙滑动防重放窗口以及 J 系列帧头与净荷的常量时间完整性校验。引擎须在认证通过后方才交付战术净荷，遇到过期时隙重放、失效密钥周期或非法明文降级帧时立即丢弃且保持窗口与密钥状态不受污染。

---

## 实现交付：Link 16 安全引擎（纯 C++17）

本仓库实现了上述任务要求的可嵌入安全引擎，产出静态库目标 `link16_security`、单元测试 `link16_tests`（CTest）与端到端演示 `link16_demo`。仅使用 C++17 标准库，不依赖 OpenSSL 或任何第三方代码。

### 目录结构
- `include/link16/types.hpp`：`SlotCoordinate`（Epoch/Frame/Slot 三级编号与线性映射）、`TimeGeometry`、`EngineConfig`、`RejectReason`、帧标志、根密钥材料。
- `include/link16/crypto.hpp` 与 `src/crypto.cpp`：自研 SHA-256、流式 HMAC-SHA256（RFC 4231 向量校验通过）、常量时间字节比较、HMAC-SHA256 计数器模式密钥流。
- `include/link16/cvll.hpp` 与 `src/cvll.cpp`：传输层/报文层双 CVLL 管理；周期密钥域分离派生；`Pending → Active → Expired` 生命周期与轮换事件。
- `include/link16/replay_window.hpp` 与 `src/replay_window.cpp`：定长位图 + 水位的三级时隙滑动防重放窗口（`Accept / TooOld / Duplicate` 三态探测，字级移位，零动态扩容）。
- `include/link16/j_frame.hpp` 与 `src/j_frame.cpp`：16 字节 J 系列规范帧头（`J<family>.<number>`、源/目的 STN、序列号）与 32 字节大端外层时隙帧头、线格式解析/组帧。
- `include/link16/engine.hpp` 与 `src/engine.cpp`：`Link16SecurityEngine::seal/open` 事务化保护与校验流水线、审计计数。
- `include/link16/scheduler.hpp` 与 `src/scheduler.cpp`：`PayloadScheduler`，仅在认证通过后按 J 标签（精确 `family.number` → family → 默认）投递战术净荷。
- `tests/test_link16.cpp`：19 个用例、1600+ 断言（密码学已知答案向量、窗口随机化模型对比、CVLL 轮换、往返、逐字节篡改恢复、重放/过期/降级/跨周期/跨根密钥、垃圾与截断输入、调度投递、配置校验）。
- `examples/demo.cpp`：七类场景脚本化演示并自带断言。

### 构建与验证
```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/link16_demo
```
干净 Release 构建在 `-Wall -Wextra -Wpedantic -Wshadow -Wconversion` 下零警告；测试与演示在 AddressSanitizer + UndefinedBehaviorSanitizer 下均通过。Apple 纯 Command Line Tools 镜像中若 `xcode-select` 无活动开发者目录，CMake 会自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

### 线格式与双层保护模型（v1，大端）
```
OuterHeader(32) || EncJHeader(16) || EncPayload(n) || MsgTag(32) || TxTag(32)
```
- 外层头明文携带魔数 `L16J`、版本、标志、`Epoch(u64)/Frame(u16)/Slot(u16)`、两层 CVLL 周期号与长度，供时隙帧解封/调度模块路由。
- 线性时隙 `L = ((Epoch*framesPerEpoch + Frame)*slotsPerFrame + Slot)`；默认几何 `1536 slots/Frame × 64 frames/Epoch`（对应 7.8125 ms 时隙、12 s 帧）。
- 传输 CVLL 默认每个 Frame 轮换（`transportRotationSlots=1536`）：HMAC-CTR 保护 J 帧头，传输 MIC 覆盖“外层头 + 受保护 J 头 + 密文净荷 + 报文标签”的完整前缀。
- 报文 CVLL 默认每个 Epoch 轮换（`messageRotationSlots=98304`）：HMAC-CTR 保护战术净荷，报文 MIC 覆盖“外层安全上下文 + J 帧头 + 净荷”，采用 Encrypt-then-MAC。
- 周期密钥 `K(layer, p) = HMAC-SHA256(root, "LINK16/CVLL/v1" || layerByte || periodIdBE32)`，收发双方凭预置根密钥与日程一致派生。

### 接收判定流水线与状态原子性
`parseWireFrame`（魔数/版本/标志/长度边界）→ 坐标几何 → 明文降级策略（`kFlagPlaintextDowngrade` 或缺少 `Encrypted|Authenticated`）→ 窗口 `probe`（只读）→ CVLL 周期日程校验（周期号与坐标不匹配即 `KeyPeriodInvalid`，覆盖失效周期/跨周期注入）→ 传输 MIC 常量时间比较 → 报文 MIC 常量时间比较 → 双层解密与 J 头规范校验 → **唯一提交点** `window.commit(L)`。

任一环节失败都返回精确 `RejectReason` 并丢弃帧；`open` 不驱动 CVLL 轮换、不写窗口，因此过期重放、篡改、失效密钥周期、明文降级等失败帧均不会污染窗口位图或密钥生命周期。只有全部检查通过，`OpenResult.accepted` 才为真且携带明文 `jHeader/payload`，调度器随后才交付。

### 嵌入用法
```cpp
#include "link16/link16.hpp"
using namespace link16;

RootKeyMaterial roots{};            // 由终端 COMSEC 装填流程注入两层根密钥
Link16SecurityEngine engine(EngineConfig{}, roots);

JSeriesHeader jh;                   // J3.2 位置/状态类消息示例
jh.family = 3; jh.number = 2; jh.sourceTrack = 101; jh.serial = 1;
SlotCoordinate slot{0, 12, 300};    // Epoch 0 / Frame 12 / Slot 300
std::vector<uint8_t> payload{ /* J 系列战术字 */ };

std::vector<uint8_t> wire = engine.seal(jh, payload, slot); // 发送侧保护

OpenResult r = engine.open(wire);                          // 时隙解封模块喂入
if (r.accepted) {
    // r.jHeader / r.payload 仅在认证通过后可用；交给 PayloadScheduler 路由
}
```

### 安全边界说明
本引擎是对 Link 16 安全机制概念（双层 CVLL 轮换、Epoch/Frame/Slot 三级编号、滑动防重放、J 系列双层完整性）的纯标准库工程参考实现，密码原语选用公开的 SHA-256/HMAC-SHA256 与 HMAC-CTR 构造以保证可测试、可移植；它不替代 MIL-STD-6016 / STANAG 5516 规定的涉密 TRANSEC/MSEC 算法、密钥注入与控管体系。
