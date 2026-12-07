# DUKPT-AES 收单认证库

一个仅使用 C++17 标准库实现的 ANSI X9.24-3:2017 AES-DUKPT 嵌入式库，包含
AES-128/AES-192/AES-256、AES-ECB、AES-CBC、AES-CMAC、X9.24-3 派生树、
方向隔离工作密钥以及收单宿主双向报文认证。

## 功能范围

- 解析 12 字节大端 KSN：`BDK ID(4) || Derivation ID(4) || Transaction Counter(4)`。
- 由 BDK 与 `BDK ID || Derivation ID` 派生初始密钥 IK（用途 `X'8001'`）。
- 按交易计数器从最高位到最低位遍历置位比特，使用累积计数器逐级派生 IDK
  （用途 `X'8000'`），树路径与 X9.24-3 参考算法一致。
- 构造 16 字节规范派生数据，按用途、算法标识、密钥长度和设备/计数器数据派生
  PIN、请求 MAC、响应 MAC、请求数据、响应数据等独立工作密钥。
- 内置 AES-128/192/256 ECB/CBC 与 RFC 4493 AES-CMAC，支持完整或截断 CMAC。
- 收单宿主验证请求 CMAC，提交计数器状态，并使用独立响应方向密钥生成应答 CMAC；
  终端侧提供对应签名与响应验证。
- 按 `(BDK ID, Derivation ID)` 维护严格单调递增计数器，拒绝零计数器、
  置位比特数超过 16、计数器耗尽溢出、重复 KSN/回退计数器和跨用途密钥调用。
- CMake 构建静态库与无第三方依赖的单元测试；测试包含 FIPS AES 向量、
  RFC 4493 CMAC 向量、独立计算的单层/两层/16 层 DUKPT 向量、AES-256 双块 KDF、
  用途隔离、双向认证、篡改与重放拒绝。

## 派生数据布局

X9.24-3 的 128 位派生数据为：

| 字节偏移 | 长度 | 内容 |
| --- | --- | --- |
| 0 | 1 | Version，固定 `0x01` |
| 1 | 1 | 输出块序号；`Derive_Key` 对第 `i` 个输出块写入 `i` |
| 2–3 | 2 | Key Usage Indicator，大端 |
| 4–5 | 2 | Algorithm Indicator，如 AES-128=`0x0002`、AES-256=`0x0004` |
| 6–7 | 2 | Key Length，单位比特，如 AES-128=`0x0080`、AES-256=`0x0100` |
| 8–15 | 8 | IK 派生时为 `BDK ID || Derivation ID`；其他派生为 `Derivation ID || counter` |

主要用途常量：

| 用途 | 值 | 本库方向 |
| --- | --- | --- |
| `PinEncryption` | `0x1000` | PIN 加密/解密 |
| `MacGeneration` | `0x2000` | 请求方向 CMAC |
| `MacVerification` | `0x2001` | 响应方向 CMAC |
| `DataEncryption` | `0x3000` | 请求数据加密 |
| `DataDecryption` | `0x3001` | 响应数据加密/解密方向 |
| `KeyDerivation` | `0x8000` | IDK 树迭代 |
| `KeyDerivationInitial` | `0x8001` | BDK → IK |

KDF 对所需密钥长度按 128 位分块：每块复制同一派生数据并将第 2 字节改为块序号，
用当前派生密钥做 AES-ECB 加密，拼接后截断到目标密钥长度。因此 AES-256 工作密钥
使用两个输出块，AES-192 使用两个块并截取前 24 字节。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

仅构建库：

```sh
cmake -S . -B build
cmake --build build --target dukpt_aes
```

测试可执行文件也可直接运行：

```sh
./build/dukpt_tests
```

## 快速使用

```cpp
#include "dukpt_aes/auth.hpp"

using namespace dukpt;

Bytes bdk = hex_decode("000102030405060708090a0b0c0d0e0f");
Ksn ksn = Ksn::parse_hex("010203041020304000000001");
const std::string request_text = "POS_REQUEST";
const std::string response_text = "HOST_RESPONSE_OK";
Bytes request_payload(request_text.begin(), request_text.end());
Bytes response_payload(response_text.begin(), response_text.end());

PosTerminal terminal(bdk);
AcquiringHost host(bdk);

Bytes request_mac = terminal.sign_request(ksn, request_payload);
SignedRequest request{ksn, request_payload, request_mac};

SignedResponse response = host.process_request(request, response_payload);
bool response_valid =
    terminal.verify_response(ksn, response.payload, response.mac);
```

`AcquiringHost::process_request` 的顺序为：校验计数器形态和重放状态 →
派生请求方向 `0x2000` 密钥并验证 CMAC → 提交计数器 → 派生响应方向 `0x2001`
密钥并生成应答 CMAC。CMAC 校验失败不会提交计数器。

方向数据通道可使用固定 16 字节 IV 调用：

```cpp
Bytes iv = hex_decode("00112233445566778899aabbccddeeff");
Bytes ciphertext = terminal.encrypt_request_data(ksn, iv, request_payload);
Bytes plaintext = decrypt_data(
    terminal.request_data_key(ksn), KeyPurpose::RequestData, iv, ciphertext);
```

## 集成说明

- 公共头文件位于 `include/dukpt_aes/`，链接目标为 `dukpt_aes`。
- 库本身不依赖 OpenSSL、Boost、测试框架或任何网络/文件系统组件。
- `CounterTracker` 是进程内状态实现，并提供 `serialize()`/`deserialize()`
  二进制快照；生产宿主应在成功认证后原子保存该快照，启动时加载，以覆盖
  进程重启后的重放防护。
- 密钥材料位于 `dukpt::Bytes`；`DukptAes` 析构时会清零其持有的 BDK。
  高安全部署应结合安全内存、HSM 或硬件安全模块保存 BDK/IK。
- 默认 Hamming 重量策略为最多 16 个置位比特，用于限制嵌入式派生树深度；
  这是本适配层的明确安全策略，核心位遍历仍按 X9.24-3 的 MSB-first 累积方式实现。

## 目录

- `include/dukpt_aes/bytes.hpp`：字节序、十六进制、恒定时间比较。
- `include/dukpt_aes/aes.hpp` 与 `src/aes.cpp`：AES 块密码、ECB/CBC、PKCS#7。
- `include/dukpt_aes/cmac.hpp` 与 `src/cmac.cpp`：AES-CMAC。
- `include/dukpt_aes/dukpt.hpp` 与 `src/dukpt.cpp`：KSN、派生数据、DUKPT 树、计数器。
- `include/dukpt_aes/auth.hpp` 与 `src/auth.cpp`：用途类型化密钥、宿主/终端认证流程。
- `tests/dukpt_tests.cpp`：全部单元测试。
