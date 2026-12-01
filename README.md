服务器主板固件供应链安全审计平台在签署并发布 BIOS SPI Flash 镜像前，需要一套可嵌入固件签发流水线的零外部依赖 C++17 Intel Boot Guard 核验库（内置纯 C++17 SHA-256 实现，按 `-std=c++17 -Wall -Wextra -Wconversion -Werror` 编译，RSA/PSS 验签由回调提供），直接解析 FIT（Firmware Interface Table）、Key Manifest（KM）与 Boot Policy Manifest（BPM）原始二进制结构，阻断 IBB（Initial Boot Block）未覆盖代码间隙、SVN 降级与测度链断链攻击。库须实现：1）严格解析 FIT 表头（`_FIT_   ` 签名、8 位字节和校验为 0）及 Type 0x0B（KM）、Type 0x0C（BPM）与 Type 0x07（Startup ACM）条目，校验所有表项物理偏移落入 4GB 以下 SPI 映射区且互不重叠；2）解析 `KM`（`__KEYM__` 签名、`KMSVN`、`KMID`、Key Hash 列表与 Key Signature）及 `BPM`（`__ACBP__` 签名、`BPMSVN`、`BPMH`/`IBBS`/`PMSG` 元素）：强制验证 `KMSVN` 与 `BPMSVN` 不低于平台熔丝基线（防固件安全版本回滚）、验证 BPM 公钥 SHA-256 命中 KM 授权哈希表、并校验 `IBBS` 策略标志同时开启 `Verified Boot` 与 `Measured Boot` 且错误动作设为强制停机（`ENFORCE_SHUTDOWN`）；3）校验 `IBBS` 中的多段 `IBB_SEGMENT`（物理基址、长度、Flags）覆盖 Reset Vector（`0xFFFFFFF0`）及全部引导前执行代码且各段不重叠无 32 位回绕，按规范拼接全部 `OBB=0` 段重算 SHA-256 与 `IBBS` 声明的摘要常量时间比对，拦截在 IBB 段间夹带未哈希恶意代码或将启动向量移出哈希覆盖区的绕过；4）单元测试覆盖合规 FIT/KM/BPM 镜像校验、SVN 回滚拦截、BPM 公钥未在 KM 授权拦截、Reset Vector 未被 IBB 覆盖及 IBB 段间篡改检出。

## 实现交付

- `include/gsb/sha256.hpp`、`src/sha256.cpp`：纯 C++17 流式 SHA-256 与常量时间摘要比较，无第三方依赖。
- `include/gsb/boot_guard.hpp`、`src/boot_guard.cpp`：FIT/KM/BPM 原始字节解析、策略校验、SVN 基线、密钥授权、IBB 覆盖与摘要核验。
- `tests/test_boot_guard.cpp`：自带二进制夹具和轻量断言，覆盖合规镜像及全部要求的攻击路径。
- `CMakeLists.txt`：构建静态库 `gsb_boot_guard` 与测试可执行文件 `gsb_boot_guard_tests`，并注册 CTest。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

库和测试目标均使用 `-std=c++17 -Wall -Wextra -Wconversion -Werror`。在缺少活动 `xcode-select` 目录的 macOS 沙箱中，CMake 会在 `/Library/Developer/CommandLineTools/usr/bin/ar` 存在时回退到该归档器；正常 Linux/macOS 工具链不受影响。

## 流水线接入

RSA/PSS 算法不内置在库中，由签发流水线传入回调。回调接收 KM 或 BPM 内嵌公钥、待签名的精确 manifest 前缀和原始 PSS 签名：

```cpp
#include "gsb/boot_guard.hpp"

bool my_rsa_pss_verify(const std::uint8_t* key, std::size_t key_size,
                       const std::uint8_t* message, std::size_t message_size,
                       const std::uint8_t* signature, std::size_t signature_size,
                       void* user_data) {
    // 调用 OpenSSL、mbedTLS 或硬件/HSM 提供的 RSA-PSS 验签。
    (void)key; (void)key_size; (void)message; (void)message_size;
    (void)signature; (void)signature_size; (void)user_data;
    return true;
}

gsb::boot_guard::VerifyOptions options =
    gsb::boot_guard::VerifyOptions::WithPlatformSvnFloor(2);
options.pss_verify = my_rsa_pss_verify;

auto report = gsb::boot_guard::verify_boot_guard_image(
    image.data(), image.size(), options);
if (!report.valid) {
    // report.error 与 report.issues 可直接进入签发审计日志。
    return 1;
}
```

默认把原始 SPI 镜像顶部映射到 4 GiB，即 `spi_base = 0x100000000 - image_size`；若流水线使用非整 flash 镜像或自定义映射，可设置 `VerifyOptions::spi_base`。FIT 指针从镜像末尾 `0x40` 字节处读取，对应物理地址 `0xFFFFFFC0`。

## 二进制布局约定

FIT 条目严格按 Intel 16 字节通用格式小端解析：偏移 `0..7` 为物理地址（FIT 表头复用为 `_FIT_   `），`8..10` 为 24 位 Size（以 16 字节段为单位），`11` 保留，`12..13` 为 BCD 版本，`14` 的 bit 7 是 C_V、低 7 位是 Type，`15` 为校验和。FIT 表头要求含校验和字节在内的 16 字节按 8 位求和为 0。

KM/BPM 使用本库定义的显式 v1.0 小端线格式，字段与题述名称一一对应，测试夹具即该格式的参考生成器：

- KM：`__KEYM__`、版本/类型 `0x000B`、`KMSVN`、`KMID`、`total_size`、哈希数量、哈希长度 32、若干 SHA-256 授权公钥哈希，随后是长度前缀的 KM 公钥和长度前缀的 Key Signature；KM 签名覆盖哈希列表结束前的 manifest 前缀。
- BPM：起始为 `__ACBP__` 与 `BPMH` 标签，随后是 `BPMSVN`、`BPMID`、总长度；`IBBS` 元素包含版本、`policy_flags`、`error_action`、SHA-256 算法 ID `11`、32 字节 IBB 摘要、段数量、记录长度 12 和 `base/length/flags` 段记录；`PMSG` 元素包含 BPM 公钥与 BPM 签名。BPM 签名覆盖 `PMSG` 之前的完整 `BPMH + IBBS` 字节。
- `IBBS.policy_flags`：bit 0 为 `Verified Boot`，bit 1 为 `Measured Boot`；`error_action = 3` 表示 `ENFORCE_SHUTDOWN`。
- `IBB_SEGMENT.flags`：bit 0 为 `OBB`；核验摘要按 manifest 中段顺序拼接所有该位为 0 的段。

## 安全判定顺序

1. 定位并校验 FIT 指针、FIT 签名、表头校验和、条目边界与计数。
2. 校验所有非表头 FIT 组件的 32 位物理范围、16 字节对齐、SPI 映射和区间重叠，并要求存在 Type `0x07/0x0B/0x0C`。
3. 解析 KM，检查 `KMSVN >= km_svn_floor`，通过回调验证 KM 签名。
4. 解析 BPM，检查 `BPMSVN >= bpm_svn_floor`、双启动策略位和 `ENFORCE_SHUTDOWN`。
5. 校验 IBB 段长度、4 GiB 回绕、段间重叠、OBB=0 段排序后相邻无间隙，并要求连续覆盖 `0xFFFFFFF0..0x100000000` 的 16 字节 Reset Vector 窗口。
6. 计算 BPM 公钥 SHA-256 并要求命中 KM 授权哈希表，再通过回调验证 BPM/PSS 签名。
7. 按 manifest 顺序拼接全部 OBB=0 段，流式计算 SHA-256，并与 `IBBS` 摘要进行常量时间比较。

测试输出包含 130+ 项断言，覆盖合规镜像、KM/BPM SVN 回滚、未授权 BPM 密钥、Reset Vector 缺失、IBB 段间隙、段内容篡改、FIT 签名/校验和/指针损坏、PSS 回调失败、策略位错误和 FIT/IBB 重叠。
