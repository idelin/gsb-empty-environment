# BitLocker FVE 元数据共识与密钥解封库

纯 C++17 标准库实现，无第三方运行时依赖。核心库只定义宿主密码回调契约：
SHA-256 与 AES-CCM 由挂载引擎或平台密码模块提供。单元测试内置仅用于验证的
SHA-256/AES-CCM 参考实现，不进入 `bitlocker_core` 静态库。

## 构建与测试

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可以直接运行测试二进制：

```sh
./build/bitlocker_tests
```

当前仓库已用 Apple Clang 21、CMake 4.2.1 以 Debug 与 Release
`-Wall -Wextra -Wpedantic -Werror` 配置验证，14 个测试组、84 项检查全部通过。

在部分 macOS 沙箱环境中，系统 `ar`/`ranlib` 的 `xcrun` 垫片可能报告缺少
`xcrun`。此时可显式使用 CommandLineTools 中的归档器：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## 目录结构

- `include/bitlocker/bitlocker.hpp`：公开类型、错误码、回调、水印接口与主 API。
- `src/bitlocker.cpp`：小端头解析、布局校验、UTF-16 辅助与 STRETCH 派生。
- `src/datum.cpp`：8 字节 `Datum` 头、递归嵌套、边界和深度检查。
- `src/consensus.cpp`：三副本摘要核验、世代选择、内容分歧和水位回滚仲裁。
- `src/unlock.cpp`：ProtectionID 匹配、KEK 派生、VMK/FVEK 逐级解封与攻击拦截。
- `tests/test_crypto.hpp`：测试用 SHA-256 与 AES-128/256-CCM 参考实现。
- `tests/test_fixture.hpp`：合规三副本镜像和攻击变体构造器。
- `tests/test_bitlocker.cpp`：全部单元测试。

## 线格式约定

所有多字节整数均为小端序。

### 64 字节 FVE 信息头

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| `0` | 8 | 魔数 `-FVE-FS-` |
| `8` | 16 | 卷 GUID |
| `24` | 4 | `NextNonceCounter` |
| `28` | 4 | 保留 |
| `32` | 24 | `MetaOffset[0..2]`，每个为 `uint64_t` |
| `56` | 8 | 保留 |

### 48 字节元数据头

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| `0` | 4 | `Size`，元数据副本总长度 |
| `4` | 4 | `Version`，仅接受 `1` 或 `2` |
| `8` | 4 | `HeaderSize`，必须至少为 48 |
| `12` | 4 | `CopySize`，副本占用区间长度 |
| `16` | 4 | `FVEK` 算法标识 |
| `20` | 4 | `Generation`，共识世代 |
| `24` | 4 | 标志位 |
| `28` | 20 | 保留 |

布局检查会拒绝魔数错误、截断头、`Size < HeaderSize`、`CopySize < Size`、
副本越过介质末尾以及三个副本区间相互重叠。

### Datum

每个 `Datum` 以 8 字节头开始，四个字段均为 `uint16_t`：

- `DatumSize`：包含 8 字节头的总长度，必须 `>= 8`。
- `EntryType`：支持 `VMK(0x0002)`、`FVEK(0x0003)`、`VALIDATION(0x0004)`、
  `VOLUME_HEADER_BLOCK(0x000F)`；尾部共识块使用 `VALIDATION(0xFFFF)` 标记。
- `ValueType`：支持 `ERASED(0x0000)`、`KEY(0x0001)`、`UNICODE(0x0002)`、
  `STRETCH_KEY(0x0003)`、`USE_KEY(0x0004)`、`AES_CCM_ENC(0x0005)`、
  `TPM_ENC(0x0006)`、`VMK(0x0008)`、`EXTERNAL_KEY(0x0009)`。
- `ErrorStatus`：原样保留并由上层策略解释。

`VMK(0x0008)` 值容器的前 16 字节是 `ProtectionID`，其后是嵌套 `Datum`
序列。解析器递归消费这些子项，并拒绝声明长度越界、容器剩余字节不足、
超过配置深度以及最后一个完整 `Datum` 之后的尾随字节。

### 尾部校验块

每个有效副本的最后一个顶层 `Datum` 必须是 `0xFFFF` 校验块，其 32 字节值为：

```text
SHA-256(副本起点 .. 尾部校验 Datum 头之前)
```

核验使用宿主 SHA-256 回调，并通过常量时间比较摘要。损坏副本会被剔除；
若最高有效世代存在多个内容不同的有效副本，则直接返回
`GenerationConflict`。

## 共识与解封流程

1. 解析并验证 64 字节 FVE 信息头和三个副本布局。
2. 逐副本解析 48 字节元数据头与 `Datum` 树。
3. 用宿主 SHA-256 回调核验尾部 `VALIDATION(0xFFFF)` 摘要。
4. 在有效副本中选择最高 `Generation`；同世代内容摘要必须一致。
5. 通过 `WatermarkStore` 读取持久化水位，低于水位则返回
   `GenerationRollback`；解封成功后写入新水位。
6. 检查 `FVEK` 算法策略，明确拒绝 `ClearKey(0x0000)` 和未允许的降级算法。
7. 按 16 字节 `ProtectionID` 匹配唯一 VMK 保护器。
8. 从 `STRETCH_KEY` 读取 16 字节盐和 `uint32_t` 迭代次数；低于
   `UnlockRequest::min_stretch_iterations` 时拒绝。
9. 通过宿主 SHA-256 回调执行盐值、计数器分离的迭代拉伸，得到 32 字节 KEK。
10. 解析 `AES_CCM_ENC` 封装：`Nonce[12] || Ciphertext || MAC[16]`。
11. 调用宿主 AES-CCM 回调解密并取得计算标签；库使用常量时间比较 16 字节 MAC。
12. 用解出的 VMK 作为密钥解密 FVEK 封装；同一解封过程中重复出现的 12 字节
    Nonce 触发 `NonceReuse`。
13. 成功后更新持久化世代水位并返回 VMK 与 FVEK。

## 集成示例

```cpp
#include <bitlocker/bitlocker.hpp>

using namespace bitlocker;

CryptoHost host;
host.sha256 = [](ByteView input,
                 std::array<std::uint8_t, kSha256Size>& digest) -> bool {
    return MyHostSha256(input.data, input.size, digest.data());
};

host.aes_ccm_decrypt = [](const CcmRequest& request, CcmOutput& output) -> bool {
    // 宿主 AES-CCM 实现执行 CTR 解密并返回计算出的 16 字节标签。
    return MyHostAesCcmDecrypt(request, output);
};

BitlockerMetadata engine(host);
MemoryWatermark watermark(/*initial_generation=*/0);

UnlockRequest request;
request.protection_id = protection_id;
request.secret = encodeUtf16Le(password);  // BitLocker 口令通常为 UTF-16LE
request.min_stretch_iterations = 1024;    // 生产策略可提高到宿主要求的下限

UnlockResult keys;
const Status status = engine.unlock(media_view, request, &watermark, keys);
if (status != Status::Ok) {
    // 使用 statusName(status) 记录或映射到挂载引擎错误。
}
```

AES-CCM 回调契约要求：

- `CcmRequest` 中的指针在回调返回前保持有效；
- `output.plaintext` 长度必须等于 `ciphertext_size`；
- `output.computed_mac` 必须填充 16 字节计算标签；
- 库负责与封装中的 MAC 做常量时间比较。

若宿主密码库只提供“验证并解密”的一体化 API，集成层可用其底层 CCM 原语或
适配包装返回计算标签；标签不匹配时库绝不会把明文作为有效密钥继续处理。

## 测试覆盖

- 三副本完全一致时的共识选择与报告。
- 单副本被篡改后摘要失败并被剔除，其余副本继续挂载。
- 持久化水位阻断旧世代回滚，成功解封后推进水位。
- 同世代多个有效副本内容分歧时拒挂。
- 魔数、头长度、`Size < HeaderSize`、重叠和越界布局。
- `DatumSize < 8`、声明长度越界、嵌套子项越界、超深嵌套和尾随字节。
- `STRETCH_KEY` 盐/迭代次数解析、迭代下限、SHA-256 调用次数和确定性向量。
- 正确保护器与口令下 VMK/FVEK 逐级解封并比对密钥字节。
- 错误 ProtectionID、错误口令和篡改 MAC 导致的认证失败。
- `Clear Key`、算法白名单降级和裸 `KEY` FVEK 拦截。
- VMK/FVEK 跨项相同 Nonce 复用拦截。
- 缺少宿主密码回调时的明确错误。
