平台固件更新代理在刷写 Intel CSME SPI 闪存镜像前，若仅校验顶部魔数而未核对 FPT（Flash Partition Table）与下级 CPD（Code Partition Directory）的真实物理布局，篡改后的镜像可能通过重叠分区区间覆盖只读引导代码，或借伪造清单偏移让签名验证与实际加载模块指向不同字节范围。请为固件刷写宿主编写可嵌入的 C++17 核验库，对原始 SPI 闪存镜像切片执行逐层解析与防篡改校验。

库需支持定位 0x00 或 0x10 偏移处的 `$FPT` 头部（小端序解析条目数、头部版本号、头部长度与 8 位算术累加校验和，要求头部字节总和模 256 严格归零），逐项解码 32 字节分区表项中的 4 字节分区名、偏移、长度与分区类型标志，拒绝 32 位偏移加长度回绕、超出镜像总长以及任意两个有效分区之间的物理区间重叠。针对类型为代码分区的条目，库须进一步跳转到分区起始位置解析 `$CPD` 目录头与各目录项（提取低 25 位相对偏移、高 7 位压缩/霍夫曼标志与模块长度），核实每个模块均严格落在所属 FPT 分区边界之内且彼此无越界覆盖；同时将 `$MN2` 清单头中声明的模块哈希表与调用方注入的 SHA-256 回调结果逐一比对，阻断清单外孤立可执行模块、重复同名模块以及元数据条目长度篡改。整个库仅依赖 C++17 标准库，提供头文件、实现源码与构建文件，并附带覆盖合法嵌套镜像、FPT 校验和偏差、分区区间部分重叠、CPD 25 位偏移截断越界及清单哈希失配等场景的单元测试。

## 实现产物

- `include/firmware_verifier/firmware_verifier.hpp`：公共 C++17 接口、报告结构与线格式常量。
- `src/firmware_verifier.cpp`：安全小端读取、FPT/CPD/MN2 解析、区间重叠检测和哈希交叉核验。
- `tests/test_firmware_verifier.cpp`：自包含测试夹具、SHA-256 参考实现与全部要求的篡改场景。
- `CMakeLists.txt`：构建 `firmware_verifier` 静态库和 `firmware_verifier_tests`，并注册 CTest。

库本身只包含 C++17 标准库头文件；SHA-256 由刷写宿主通过回调注入，因此不会强制链接 OpenSSL 或其他加密库。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

也可以直接编译测试：

```sh
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
  src/firmware_verifier.cpp tests/test_firmware_verifier.cpp \
  -o firmware_verifier_tests
./firmware_verifier_tests
```

## 宿主集成

```cpp
#include "firmware_verifier/firmware_verifier.hpp"

#include <vector>

using namespace fwverify;

// 由宿主使用平台 crypto、OpenSSL、mbedTLS 或自研 SHA-256 实现。
bool host_sha256(const std::uint8_t* data, std::size_t size,
                 Sha256Digest& digest);

bool verify_spi_slice(const std::vector<std::uint8_t>& image) {
  VerificationReport report = verifyImage(
      image,
      [](const std::uint8_t* data, std::size_t size,
         Sha256Digest& digest) {
        return host_sha256(data, size, digest);
      });

  if (!report.valid) {
    for (const Issue& issue : report.issues) {
      // 刷写代理应记录 code/message/offset，并终止刷写。
    }
    return false;
  }
  return true;
}
```

`VerificationReport` 保留解码后的 FPT 条目、每个代码分区的 CPD 模块、MN2 哈希记录以及结构化 `IssueCode`。调用方可按错误码决定日志、审计或拒绝刷写。

## 固定切片布局

所有多字节整数均为小端序；区间使用半开区间 `[start, end)`。

- FPT 候选魔数位置：`0x00`、`0x10`。
- FPT 头：32 字节；`0x00` 为 `$FPT`，`0x04` 为 `entry_count`，`0x08` 为版本 `1`，`0x09` 为头长度 `32`，`0x0A` 为算术校验和。校验时对 `header_length` 个头部字节逐字节模 256 累加，包含校验和字节后的余数必须为 `0`。
- FPT 表项：每项 32 字节；`0x00` 为 4 字节分区名，`0x04` 为物理偏移，`0x08` 为长度，`0x0C` 为 `type_flags`。低字节等于 `0x01` 时视为代码分区；`0x10` 至 `0x1F` 保留。
- CPD 头位于代码 FPT 分区起始；布局与 FPT 头同形，魔数为 `$CPD`，默认头长度和表项步长均为 32。
- CPD 表项：`0x00` 为 12 字节 NUL 填充模块名，`0x0C` 为偏移字；低 25 位是分区相对偏移，高 7 位是压缩/Huffman 标志；`0x10` 为模块长度；`0x14` 为角色（`1` 可执行、`2` MN2 描述符、`3` 元数据）。
- MN2 头：32 字节；`0x00` 为 `$MN2`，`0x04` 为版本 `2`，`0x08` 为记录数，`0x0C` 为哈希表相对偏移 `32`，`0x10` 为记录大小 `48`，`0x14` 为哈希表长度。
- MN2 哈希记录：48 字节；`0x00` 为 12 字节模块名，`0x0C` 为记录长度 `48`，`0x10` 为模块实际字节范围的 SHA-256。

## 核验顺序

1. 定位 `0x00`/`0x10` 的 `$FPT`，校验头部长度、版本和累加和。
2. 完整解码 32 字节 FPT 表项，检查 `offset + length` 的 32 位回绕、镜像边界和所有有效分区重叠。
3. 对代码分区在其物理起始处解析 `$CPD`，提取 25 位偏移和 7 位压缩标志。
4. 检查每个 CPD 模块落在 FPT 分区内，且模块之间、模块与 CPD 目录之间不存在覆盖。
5. 通过 CPD 的 `$MN2` 描述符或受控魔数扫描定位清单，校验 MN2 表头、表长和每条元数据记录长度。
6. 用注入的 SHA-256 回调计算 CPD 可执行模块实际字节范围，与 MN2 记录逐一比对。
7. 交叉检查 CPD 可执行模块与 MN2 记录集合：拒绝清单外模块、缺失哈希记录、重复名称和哈希不一致。

测试覆盖合法 `0x00` 与 `0x10` 嵌套镜像、FPT 校验和偏差、BOOT/CODE 部分重叠、CPD 25 位偏移越界、模块载荷哈希失配、孤立可执行模块、重复名称、MN2 记录长度篡改、FPT 回绕/越界以及回调失败。
