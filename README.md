# dmrpsync — DMR PI / EMB-LC 加密同步组件（C++17 标准库）

面向应急指挥与轨道调度的 DMR（ETSI TS 102 361 / DMRA 增强保密）数字集群
基站解调宿主，提供一套**仅依赖 C++17 标准库**、可静态链接嵌入的加密同步
组件。组件内部自行实现 AES-256-OFB 密钥流引擎与 CRC-16，完成 Privacy
Indicator（PI）Header 校验、EMB/LC MI 分片重组、32 位 LFSR 滚动、
Late Entry 中途切入同步，以及降级 / 未注册 Key ID / MI 停滞重放 / CRC
篡改 / 分片长度异常的拦截。

## 需求与实现对照

| 任务要求 | 实现位置 | 测试覆盖 |
| --- | --- | --- |
| 自实现 AES-256-OFB 密钥流引擎 | `src/aes256_ofb.cpp`、`include/dmrpsync/aes256_ofb.hpp` | FIPS-197 AES-256 KAT、NIST SP 800-38A AES-256-OFB KAT（与 OpenSSL 独立向量一致）、往返/异 MI 异密钥流 |
| 自实现 CRC-16 | `src/crc16.cpp`（CRC-16/CCITT-FALSE，poly `0x1021`，init `0xFFFF`） | `"123456789" → 0x29B1`、空串 `0xFFFF`、篡改检出 |
| 解析 PI Header（Algorithm ID / Key ID / 32 位 MI / 校验码） | `src/pi_header.cpp` | 编解码往返、长度/魔数/版本/CRC 异常 |
| 强制 Algorithm ID = AES-256 `0x25`，拒绝明文/弱 BP/AES-128 降级 | `PiHeader::validate`、`DmrSyncReceiver::ingestPi` | `0x00/0x01/0x24/0x02` 全部 `UnsupportedAlgorithm`；改算法字节不修 CRC → `BadCrc`；重算 CRC 的降级头 → 策略拒绝 |
| 360 ms 超帧边界按 `x^32+x^22+x^2+x+1` 更新 MI | `src/lfsr32.cpp`（`MiLfsr::advance`、`SuperframeMiClock`，周期常量 `360`） | 13 个固定向量 + 独立 GF(2) 参考实现逐拍比对 + 10 万拍非零 |
| EMB/LC 分片承载 MI，Late Entry 重组恢复并核对后续演进 | `src/emb_fragment.cpp`、`src/mi_reassembler.cpp`、`src/superframe.cpp` | 乱序重组、混合纪元、第 3 帧切入恢复 MI₃ 并验证 MI₄/MI₅ 链；PI+EMB 双路径 |
| 阻断未注册 Key ID | `src/key_registry.cpp` + PI 策略 | 未知 Key ID → `UnknownKeyId`；密钥长度 31/空 → `BadKeyLength` |
| 阻断 MI 停滞 / 重放 | 接收端状态机 `DmrSyncReceiver::handleCandidate` | 同 MI 跨边界 → `MiStall`；旧序号/重复帧/历史 MI 复用 → `MiReplay` |
| 阻断 CRC 篡改 | PI 与每个分片均带 CRC-16 | 翻转 MI/CRC/分片载荷/序号 → `BadCrc` |
| 阻断分片长度异常 | `EmbFragment::parse` / `MiReassembler` | 8/10 字节截断加长 → `MalformedLength`；index≥total、total≠4 → `FragmentBounds` |
| CMake 工程 + 测试套件 | `CMakeLists.txt`、`tests/`、`examples/` | `ctest` 两个用例：`unit_tests`（15 组、450 项断言）与 `demo_smoke` |

## 目录结构

```
CMakeLists.txt              # 静态库 dmrpsync + 测试 + 演示；C++17，无外部依赖
include/dmrpsync/           # 公开 API（仅标准库头）
  common.hpp                # 错误码、状态、大端编解码、协议常量
  crc16.hpp                 # CRC-16/CCITT-FALSE
  aes256_ofb.hpp            # AES-256 块密码 + AES-256-OFB 密钥流
  lfsr32.hpp                # 32 位 LFSR 与 360 ms 超帧时钟
  key_registry.hpp          # Key ID -> 32 字节 AES-256 密钥注册表
  pi_header.hpp             # PI Header 线格式与策略校验
  emb_fragment.hpp          # EMB/LC MI 分片线格式
  mi_reassembler.hpp        # 四分片 MI 重组器（乱序/纪元/冲突）
  superframe.hpp            # DmrSender（发送流）与 DmrSyncReceiver（同步状态机）
  dmrpsync.hpp              # 一次性包含的 umbrella 头
src/                        # 库实现
tests/test_dmrpsync.cpp     # 全部单元/集成测试（自带极简断言框架）
examples/dmr_sync_demo.cpp  # 端到端演练（同时作为 CTest 冒烟用例）
```

## 构建与测试

要求：CMake ≥ 3.16、支持 C++17 的编译器（Apple Clang / GCC / Clang）。
工程不使用任何第三方库或网络依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

直接运行：

```bash
./build/dmrpsync_tests      # 450 项检查，全部通过时退出码 0
./build/dmr_sync_demo       # 打印完整流/Late Entry/攻击拦截演练
```

可选的内存与未定义行为检查：

```bash
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug -DDMRPSYNC_ENABLE_SANITIZERS=ON
cmake --build build-san -j
ASAN_OPTIONS=detect_leaks=0 ./build-san/dmrpsync_tests
```

> macOS 最小工具链镜像说明：若 `/usr/bin/ar`、`/usr/bin/ranlib` 是
> xcode-select 派发桩且活动开发者目录缺失，CMake 会自动改用
> `/Library/Developer/CommandLineTools/usr/bin` 下的真实归档工具（仅在该
> 桩被选中且真实工具存在时生效，常规环境不受影响）。

## 线格式约定（组件级映射）

多字节字段一律大端。CRC 统一为 CRC-16/CCITT-FALSE
（poly `0x1021`、init `0xFFFF`、不反射、不异或输出）。

**PI Header（12 字节）**

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 2 | 魔数 `0x50 0x49`（"PI"） |
| 2 | 1 | 版本 `0x01` |
| 3 | 1 | Algorithm ID：`0x25`=AES-256（唯一接受值）；`0x00` 明文、`0x01` 基础保密、`0x24` AES-128 均拒绝 |
| 4 | 2 | Key ID（注册表键） |
| 6 | 4 | 32 位 MI（本超帧链值） |
| 10 | 2 | 对偏移 `[0,10)` 的 CRC-16 |

**EMB/LC MI 分片（9 字节，每个 360 ms 超帧 4 片）**

| 偏移 | 长度 | 字段 |
| --- | --- | --- |
| 0 | 1 | 标签 `0xE1` |
| 1 | 1 | 高 4 位=总片数（4），低 4 位=片序号（0..3） |
| 2 | 1 | MI 的第 `index` 个大端字节（index 0 为最高字节） |
| 3 | 4 | 超帧序号 `seq` |
| 7 | 2 | 对偏移 `[0,7)` 的 CRC-16 |

**MI 滚动**：状态字 `S` 的第 `i` 位表示 `x^i` 系数，一个 360 ms 边界执行
`S' = (x·S) mod P`，其中 `P(x)=x^32+x^22+x^2+x+1`。实现为
`S' = (S<<1) ^ (S 最高位 ? 0x00400007 : 0)`（`0x00400007` 为
`x^22+x^2+x+1` 的低 32 位反馈掩码，`x^32` 项由左移溢出处理）。
该递推非零状态永不归零，测试固定向量见 `test_lfsr_vectors`。

**语音加解密**：每个超帧以该帧 MI 派生 16 字节 OFB IV
（MI 大端置于 IV 前 4 字节，其余清零），密钥为 Key ID 注册的 32 字节
AES-256 密钥；AES-256-OFB 产生连续密钥流与语音载荷异或，加密/解密同一
操作。MI 在每个边界推进一次，因此各超帧密钥流相互独立且可由同步后的 MI
链复现。

## 接收端同步与拦截状态机

`DmrSyncReceiver` 同时消费 PI Header 与 EMB/LC 分片：

1. `ingestPi`：结构解析 → CRC → 版本/魔数 → **算法必须为 `0x25`** →
   **Key ID 必须已注册**；任一失败返回对应 `Error`，且不绑定解密密钥。
2. `ingestEmbRaw`：分片长度/标签/序号范围/CRC 校验后进入 `MiReassembler`；
   集齐同纪元 4 片即恢复 MI。
3. 首个完整 MI 集合锚定链（**Late Entry 切入同步**），若此前已收到 PI，
   则交叉核对 PI MI 与重组 MI（不一致 → `PiMiMismatch`）。
4. 后续集合按 `seq` 差值用 LFSR 跨步期望
   `expected = advanceN(lastMi, seq-lastSeq)`：
   - `seq == lastSeq` 且 MI 相同 → `MiReplay`（重复超帧）；
   - `seq < lastSeq` → `MiReplay`（旧超帧回放）；
   - 新边界但 `mi == lastMi` → `MiStall`（MI 停滞）；
   - `mi == expected` → 接受并推进；
   - MI 曾在历史链中出现 → `MiReplay`（MI 复用）；
   - 否则 → `MiEvolution`（演进不一致，疑似篡改/注入）。
5. `decryptVoice(mi, ...)` / `decryptLatest` 仅在存在已接受 PI 与注册密钥
   时执行，使用已认证的帧 MI 生成 OFB 密钥流。

所有拒绝均保留明确错误码与可读 `detail`，宿主可据此计数、告警或丢弃该
超帧；核心库不使用异常、不打印日志，适合基带/嵌入式宿主集成。

## 嵌入集成示例

```cpp
#include "dmrpsync/dmrpsync.hpp"
using namespace dmrpsync;

KeyRegistry keys;                       // 由安全 provisioning 加载
keys.registerKey(0x4D52, key32.data(), key32.size());

DmrSyncReceiver rx(keys);
rx.ingestPi(piWire.data(), piWire.size());          // 含 0x25/KeyID/MI/CRC
for (const auto& frag : embFragments)
    rx.ingestEmbRaw(frag.data(), frag.size());       // 集齐 4 片自动同步

Bytes plain;
if (rx.decryptLatest(encryptedVoice, plain)) {       // 按最近认证 MI 解密
    // 将 plain 送入 AMBE+2 解码/调度链路
}
```

发送侧对应使用 `DmrSender`：`encodeAt(seq, voice)` 或时钟驱动的
`encodeNext(voice)` 产出 `SuperframeFrame`（帧 MI、密文、4 个分片线格式），
`callPiHeader()` / `piHeaderForMi(mi)` 产出 PI Header。完整可运行范例见
`examples/dmr_sync_demo.cpp`。

## 测试覆盖

- AES-256 FIPS-197 Appendix C.3 向量；AES-256-OFB NIST SP 800-38A 四块向量
  （密钥/IV/明文/密文/首块密钥流均硬编码核对）；OFB 往返与长度边界。
- CRC-16/CCITT-FALSE 标准检查值与增量更新。
- LFSR 固定向量、与通用 GF(2) 归约参考实现一致性、时钟/跨步语义、360 ms 常量。
- PI 与分片的编解码、CRC 篡改、长度/魔数/版本/序号异常。
- 算法降级矩阵（明文 / BP / AES-128 / 其他）与 Key ID 注册策略。
- 8 帧超帧流端到端加解密（每帧密文≠明文、解密还原、错误 MI 得不到明文）。
- Late Entry 第 3 帧切入：纯 EMB 恢复、PI+EMB 交叉核对、后续 LFSR 演进。
- 攻击序列：演进篡改、MI 停滞、旧帧回放、重复帧、历史 MI 复用、CRC 篡改、
  分片长度/越界，以及攻击后真实第 6 帧仍可正常同步。

## 说明

本组件按题目给定的安全策略与常量实现；PI/EMB 的具体字节布局是组件为可测、
可嵌入而定义的紧凑线格式（字段语义与 DMR/DMRA 的 PI、EMB/LC、32 位 MI、
CRC-CCITT 实践对应），其中算法 ID `0x25`=AES-256、LFSR 多项式与 360 ms
边界均严格采用任务规范值。接入真实空口时，宿主需在外层完成 BPTC(196,96)、
时隙/帧同步与 AMBE+2 编解码，并按现场密钥分发体系填充 `KeyRegistry`。
