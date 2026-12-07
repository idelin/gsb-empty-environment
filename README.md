# uwb-sts-guard

纯 C++17 标准库实现的 IEEE 802.15.4z HRP UWB 安全测距组件：扰码时间戳序列
（STS, Scrambled Timestamp Sequence）生成/校验，以及面向数字车钥匙与精确定位
网关宿主的防中继测距裁决。**零外部依赖**（仅 C++17 标准库），交付公共头文件、
源码、CMake 构建与单元测试，可静态链接，也可通过 `find_package(uwb-sts)` 导入。

## 能力概览

- 内置 FIPS-197 AES-128 前向密码与 AES-128-CTR DRBG，无需 OpenSSL/mbedTLS。
- STS 块派生严格采用任务约定的向量构造：
  `STS_block_i = AES-128(K_session, V_upper(96 bit) || BE32(V_lower + i))`，
  其中 `V_upper` 为 12 字节静态会话前缀，`V_lower` 为 32 位递增计数器。
- 解析 SP0/SP1/SP2/SP3 帧模式与一至三段 STS 布局：语义校验、26 字节二进制描述符
  序列化、32 位 PHY 配置字打包/严格解析。
- 高安全策略下 **fail-closed 拒绝 SP0 无认证降级**；策略可显式放开用于遗留对端。
- 接收端按对端标识维护独立安全状态：`V_upper` 会话前缀绑定、`V_lower` 严格单调
  递增、32 位上限锁止、多块跨度跨 `2^32` 拒绝、已见计数器与帧指纹重放缓存。
- 裁决流水线：常量时间 STS 比对 → TWR ToF 解算与物理距离窗口 → STS 相关峰 ToF
  与 TWR 一致性窗口 → 前导/后导脉冲 ED/LC 残差阈值 → 帧新鲜度。
- 每种拒绝都返回细粒度 `RejectReason` 与可读消息；只有全部检查通过才提交对端状态，
  被拒帧不会消耗计数器或污染重放缓存。

## 目录结构

```
include/uwb_sts/
  aes128.h          FIPS-197 AES-128 与常量时间比较
  codec.h            大端编解码、十六进制、FNV-1a 指纹
  drbg.h             AES-128-CTR DRBG 与 STS 块/流派生
  sts_config.h       SP0..SP3、多段布局、描述符与配置字解析
  sts_sequence.h     整帧 STS 生成与校验
  verdict.h          RejectReason / Verdict
  peer_state.h       按对端的计数器锁与重放状态
  ranging_guard.h    TimingPolicy / 帧输入 / RangingGuard 裁决器
  uwb_sts.h          伞式头文件
src/                 上述模块的实现（7+1 个翻译单元）
tests/               零依赖测试框架与 31 个测试用例（171 条断言）
examples/demo_ranging.cpp  合法 SP3 + 五类攻击的端到端演示
cmake/UwbStsConfig.cmake.in  find_package 包配置模板
CMakeLists.txt       静态库 + 测试 + 示例 + 安装/导出规则
```

## 构建与测试

需要 CMake ≥ 3.16 与支持 C++17 的编译器（Clang/GCC/AppleClang）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/uwb_sts_demo
```

CMake 选项：

- `UWB_STS_BUILD_TESTS`（默认 ON）：构建 `uwb_sts_tests` 并注册 CTest。
- `UWB_STS_BUILD_EXAMPLES`（默认 ON）：构建 `uwb_sts_demo`。
- `UWB_STS_WARNINGS_AS_ERRORS`（默认 OFF）：开启 `-Werror`。

当前环境已验证：Apple Clang 21 下 `-Wall -Wextra -Wpedantic -Wshadow -Werror`
零警告；`ctest` 31/31 用例通过；ASan+UBSan 构建下全部用例通过。

> 沙箱说明：若 macOS 上 `/usr/bin/ar`、`/usr/bin/ranlib` 是失效的
> xcode-select 桩，CMake 会自动回退到
> `/Library/Developer/CommandLineTools/usr/bin/ar|ranlib`；标准 Linux/CI 环境
> 不受影响。

## 安装与导入

```bash
cmake --install build --prefix /opt/uwb-sts
```

下游 CMake 工程：

```cmake
find_package(uwb-sts 1.0.0 REQUIRED)
add_executable(my_gateway main.cpp)
target_link_libraries(my_gateway PRIVATE uwb::sts)
```

也可以直接使用已安装头文件与静态库：

```bash
clang++ -std=c++17 -I/opt/uwb-sts/include main.cpp \
    /opt/uwb-sts/lib/libuwb_sts.a -o my_gateway
```

## 快速使用

```cpp
#include <uwb_sts/uwb_sts.h>
using namespace uwb_sts;

Aes128Key key = /* 16 字节会话密钥 */ {};
VUpper upper = /* 12 字节 V_upper 会话前缀 */ {};

TimingPolicy policy;                 // 默认高安全策略：拒绝 SP0
policy.max_tof_ns = 200;            // ~60 m 防中继距离窗
policy.ed_lc_tolerance_ns = 16;      // ED/LC 残差容忍窗

RangingGuard guard(policy);
guard.registerPeer("digital-key-A7", key, upper, /*counter_ceiling=*/0x00010000u);

StsFrameConfig cfg = makeCanonicalConfig(StsMode::Sp3, {2, 1, 2});
StsFrameMaterial frame = createStsFrame(key, upper, /*v_lower=*/1, cfg);

RangingFrameInput in;
in.peer_id = "digital-key-A7";
in.config = cfg;
in.v_upper = upper;
in.v_lower = 1;
in.sts_captured = frame.sts;        // 网关 PHY 捕获的 STS 字节
in.timestamps = {0, 10, 5010, 5020};// t0,t1,t2,t3（归一化 ns）
in.has_sts_correlation_tof = true;
in.sts_correlation_tof_ns = 10;
in.pulse.preamble_ed_residual_ns = 0;

Verdict verdict = guard.verify(in);  // 全通过才提交计数器/指纹
if (!verdict.accepted) {
    // verdict.reason: Sp0Downgrade / ReplayFrame / CounterNotMonotonic /
    // CounterLockExceeded / PrefixMismatch / StsMismatch /
    // TimingWindowExceeded / TimingConsistencyMismatch / EdLcAnomaly ...
}
```

## 威胁与检查映射

| 威胁 | 组件检查 | 拒绝原因 | 覆盖测试 |
| --- | --- | --- | --- |
| SP0 降级攻击 | 高安全策略模式门禁 | `Sp0Downgrade` / `ModePolicyRejected` | `guard_rejects_sp0_downgrade_under_high_security` |
| DRBG 派生错误 | AES-128/CTR 标准 KAT + 端到端裁决 | `StsMismatch` | `drbg_*`、`guard_end_to_end_drbg_known_answer` |
| 重放测距帧 | 已见计数器 + 帧指纹缓存 | `ReplayFrame` | `guard_blocks_replay_frames_and_duplicate_counters` |
| 计数器回绕/复用 | 严格 `>` 单调 + 高水位 | `CounterNotMonotonic` | `guard_enforces_strict_monotonicity_and_wrap_reuse` |
| 计数器越上限 | 32 位 ceiling 锁止 | `CounterLockExceeded` | `guard_enforces_32bit_upper_lock` |
| 32 位跨度回绕 | `v_lower + blocks - 1 > 2^32` | `CounterWrapOverflow` | `peer_counter_guard_unit_rules`、`drbg_32bit_counter_wrap_is_defined` |
| 跨会话前缀混用 | 按 peer 绑定比对 `V_upper` | `PrefixMismatch` | `guard_rejects_cross_session_prefix_mixing`、`guard_isolates_per_peer_counter_state` |
| STS 篡改 | 常量时间序列比对 | `StsMismatch` | `guard_rejects_tampered_sts_and_does_not_commit` |
| 中继延时 | TWR ToF 物理窗口 | `TimingWindowExceeded` | `guard_blocks_relay_delay_beyond_distance_window` |
| STS/时间戳不一致 | 相关峰 ToF vs TWR 窗口 | `TimingConsistencyMismatch` | `guard_enforces_sts_twr_consistency_window` |
| ED/LC 早检迟交 | 前/后导四类残差阈值 | `EdLcAnomaly` | `guard_intercepts_ed_lc_pre_postamble_timing_anomalies` |
| 过期帧 | 到达时间−帧时间新鲜度窗 | `StaleFrame` | `guard_enforces_frame_freshness_and_can_disable` |
| 畸形时间戳 | TWR 顺序与区间校验 | `TimingInvalid` | `guard_rejects_malformed_timestamp_exchange` |
| 未知对端 | 注册表查找 | `UnknownPeer` | `guard_rejects_unknown_peer` |
| 非法帧配置 | 模式/段数/布局一致性 | `ConfigInvalid` | `test_config.cpp` 全部用例 |

## 已知答案向量（独立校验）

AES 实现首先通过 FIPS-197 AES-128 标准向量
（key `000102…0f`，plaintext `001122…ff` →
`69c4e0d86a7b0430d8cdb78070b4c55a`）。STS 派生向量由系统 LibreSSL
`openssl enc -aes-128-ecb` 独立计算并硬编码进测试：

- key `000102030405060708090a0b0c0d0e0f`，`V_upper = 0102030405060708090a0b0c`
  - `V_lower=1` → `93e3cc7525121b934ef608c1537c1159`
  - `V_lower=2` → `0605682633f55fc5385c0d45add86d35`
- 通用 CTR 首块对照 NIST SP 800-38A（key `2b7e15…4f3c`，counter
  `f0f1…feff`）→ `ec8cdf7398607cb0f2d21675ea9ea1e4`。

## 模型边界

本组件是在“零外部依赖、纯 C++17”约束下，按任务明确给出的 802.15.4z HRP STS
构造（AES-128-CTR DRBG + `V_upper/V_lower` 计数器）实现的干净室安全裁决库，
用于网关宿主集成与策略验证。STS 位到调制符号的映射在本抽象中取“每个 128 位块
对应 128 个 STS 符号”，段落在帧时间线上的坐标以组件内统一符号时间线表示；所有
时序阈值（ns）均可通过 `TimingPolicy` 按实际 PHY 标定。它不包含完整 PHY/MAC
协议栈、密钥协商或实际 UWB 射频前端；部署时应由宿主把 PHY 解析出的模式、布局、
捕获 STS、时间戳与 ED/LC 残差填入 `RangingFrameInput`。
