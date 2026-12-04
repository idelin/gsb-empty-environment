# GSB Bluetooth Mesh 离线核验库

面向 Bluetooth SIG Mesh Profile 1.1 广播泛洪报文的嵌入式 C++17 核验库。它离线接收原始 Mesh Network PDU 序列，完成密钥派生、去混淆、双层 AES-CCM 认证、分段重组、`SeqAuth` 重放仲裁和子网域校验。

核心库只依赖 C++17 标准库，不链接 OpenSSL、mbedTLS 或其他密码库。AES-128-ECB 由宿主通过回调注入，因此可以复用固件已有 AES 硬件/软件实现。单元测试自带一个纯 C++ AES-128 测试夹具，并使用 FIPS-197 与 RFC 4493 向量验证。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

可选参数：

- `-DGSB_MESH_BUILD_TESTS=ON/OFF`：是否构建 `gsb_mesh_tests`，默认 `ON`。
- `-DCMAKE_AR=/path/to/ar`、`-DCMAKE_RANLIB=/path/to/ranlib`：在 Xcode 占位工具环境中显式指定真实归档工具。

在当前最小 CommandLineTools 环境中，CMake 会尝试解析 `CMAKE_CXX_COMPILER` 的真实路径并使用同目录的 `ar`/`ranlib`。

## 嵌入方式

可将本目录作为 CMake 子目录加入，或直接编译 `src/*.cpp` 并将 `include/` 加入包含路径。CMake 目标 `gsb_mesh_core` 已公开导出 `include/`。

```cpp
#include "gsb/mesh.hpp"

static void host_aes128_ecb(const std::uint8_t key[16],
                            const std::uint8_t input[16],
                            std::uint8_t output[16],
                            void* user_data) {
    // 接入宿主 AES-128-ECB；回调必须执行单块加密。
    (void)key; (void)input; (void)output; (void)user_data;
}

int main() {
    using namespace gsb::mesh;

    AesEcbCallback aes{host_aes128_ecb, nullptr};

    SubnetConfig subnet;
    subnet.name = "lighting-subnet";
    subnet.net_key = AesKey{}; // 填入 16 字节 NetKey
    subnet.iv_index = 0x58437af2u;
    subnet.accept_previous_iv = false;
    subnet.app_keys.push_back({"sensor-app", AesKey{}}); // 填入 16 字节 AppKey

    MeshMonitor monitor(aes, std::vector<SubnetConfig>{subnet});

    const Bytes pdu{}; // 从广播捕获或宿主队列取得的原始 Network PDU
    PacketVerdict verdict = monitor.process(ByteSpan(pdu));

    if (verdict.status == MeshStatus::Ok) {
        // verdict.network：网络头、IV、SRC/DST、解密后的 TransportPDU。
        // verdict.access：单包或重组后解密的 Access PDU 与 TransMIC。
    }
}
```

批量序列可调用 `MeshMonitor::process_sequence(const std::vector<Bytes>&)`；监视器内部按 `SRC` 维护 `SeqAuth` 账本和分段重组状态。

## 模块划分

- `include/gsb/mesh/mesh_types.hpp`：字节类型、状态码、大端读写、常量时间比较、地址校验。
- `include/gsb/mesh/aes_cmac.hpp` 与 `src/aes_cmac.cpp`：宿主 AES-ECB 之上的 RFC 4493 AES-CMAC。
- `include/gsb/mesh/kdf.hpp` 与 `src/kdf.cpp`：`k2(NetKey, 0x00)`、`NID/EncryptionKey/PrivacyKey` 和 `k4(AppKey)` 的 6 位 `AID`。
- `include/gsb/mesh/ccm.hpp` 与 `src/ccm.cpp`：L=2、13 字节 Nonce 的 AES-CCM seal/open，以及 Network/Application Nonce 构造。
- `include/gsb/mesh/network.hpp` 与 `src/network.cpp`：IVI/NID、IV 宽限窗口、PECB 去混淆、Network Nonce、32/64 位 NetMIC、网络封包构造。
- `include/gsb/mesh/transport.hpp` 与 `src/transport.cpp`：SEG/AKF/AID/SZMIC/SeqZero/SegO/SegN 解析、分段重组与冲突检测、TransMIC 验算。
- `include/gsb/mesh/replay.hpp` 与 `src/replay.cpp`：按 `SRC` 的 56 位 `SeqAuth` 严格单调/重复窗口重放引擎。
- `include/gsb/mesh/monitor.hpp` 与 `src/monitor.cpp`：NID/子网选择、白名单、双层密钥域绑定、状态编排和裁决结果。

## 关键协议实现

网络首字节按大端位序解释为 `IVI = bit7`、`NID = bits6..0`。`IVI` 是 `IV Index` 最低位；默认只接受当前 `IV Index` 对应位。启用 `accept_previous_iv` 后，仅允许 `IV_current - 1` 的旧 IV 世代；当 `IV_current == 0` 时禁止下溢。

混淆输入严格使用：

```text
Privacy Random = (EncDST || EncTransportPDU || NetMIC)[0..6]
Privacy Plaintext = 0x0000000000 || IV Index(4, big-endian) || Privacy Random(7)
PECB = AES-128-ECB(PrivacyKey, Privacy Plaintext)
ObfuscatedData = (CTL || TTL || SEQ(24) || SRC(16)) XOR PECB[0..5]
```

Network Nonce 为 13 字节：`0x00 || CTL/TTL || SEQ24 || SRC16 || IV32 || 0x0000`。`CTL=0` 强制 4 字节 NetMIC，`CTL=1` 强制 8 字节 NetMIC。

Application Nonce 为：`0x01 || ASZMIC/Pad || SEQ24 || SRC16 || DST16 || IV32`。分段消息的 `SEQ24` 取首段完整网络序列号；`SeqZero` 是其低 13 位。分段头按规范跨字节连续打包，例如 `SZMIC=1, SeqZero=0x1849, SegO=2, SegN=5` 的前四字节为 `EA E1 24 45`。

## 测试覆盖

`tests/` 中的 CTest 可执行文件包含 163 项断言，覆盖：

- FIPS-197 AES-128-ECB 与 RFC 4493 CMAC 向量。
- `k2`/`k4` 确定性、NID/AID 位宽和回调缺失处理。
- 合法单包 AppKey/DevKey 双层 PDU。
- 合法三段分段 PDU、64 位 TransMIC（`SZMIC=1`）和重组后 MIC。
- NetMIC/TransMIC 篡改、`CTL` 翻转与 64→32 位 MIC 截断降级。
- 同一 `SeqAuth` 重放和分段重传。
- 非法 `SRC=0x0000`、旧 IV 越窗、IV=0 下溢。
- `SeqZero` 伪造、同 `SegO` 不同内容/不同 `SegN` 的分段覆盖冲突。
- 未知 NID、跨 AppKey/AID 域、跨子网 SRC 白名单拒绝。
- ASan/UBSan 下同一套测试无报告。

本库解析的是已经从 BLE 广播 AD 结构或 Bearer 中取出的 Mesh Network PDU，不负责解析广播 AD Type、GATT Proxy 封装或传输层重传调度。
