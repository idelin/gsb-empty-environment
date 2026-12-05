# isorr — ISO 9660 + Rock Ridge 只读挂载层库

零外部依赖的 C++17 库，面向云镜像只读引导介质与嵌入式固件驱动，实现
ECMA-119（ISO 9660）与 SUSP / RRIP 1.12（Rock Ridge）的编解码与 POSIX
路径查找。以严格标志编译且零告警：

```
-std=c++17 -Wall -Wextra -Wconversion -Werror -pedantic
```

## 功能覆盖

- **ECMA-119 双字节序**：`uint16`/`uint32` Both-Byte Order 字段的小端/大端
  一致性校验；Primary Volume Descriptor 解析与卷空间、块大小、根目录校验。
- **目录记录**：2048 字节扇区对齐解析，零长度填充自动跳至下一扇区起始；
  多 Extent 大文件按 `0x80` Multi-Extent 标志顺序拼接。
- **SUSP 解析器**
  - `SP`：校验 `0xBE 0xEF` 字节与 `LEN_SKP`。
  - `CE`：跨扇区 Continuation Area 链式读取，含跳转环路检测、深度上限与
    越界保护。
  - `ST`：终止符，忽略后续填充。
- **RRIP 条目**
  - `PX`：POSIX mode/UID/GID/硬链接数。
  - `NM`：长文件名，多条 `CONTINUE` 拼接，拒绝含 `/` 或 NUL 的非法名。
  - `SL`：符号链接分量 `CONTINUE`/`CURRENT`/`PARENT`/`ROOT` 还原完整路径。
  - `CL`/`PL`/`RE`：深度超过 8 层目录的重定位、占位与透明挂载，`RE` 条目的
    物理副本在枚举时隐藏。
- **镜像生成器**：构造含 CE 链、多 Extent 大文件、重定位深层目录、长名与
  符号链接的镜像，并支持全量往返验证。

## 目录结构

- `include/isorr/isorr.hpp`：唯一公共头（块设备、`Image`、生成器 API）。
- `src/common.hpp` / `src/block_device.cpp`：字节序、窄化转换、内存/文件设备。
- `src/susp.*`：SUSP/RRIP 条目解析器与 CE 防环。
- `src/reader.*` / `src/image.cpp`：PVD、目录树缓存、路径查找与文件读取。
- `src/writer.*`：镜像生成器。
- `tests/`：往返、负面、跨扇区边界三套测试。

## 快速使用

```cpp
#include "isorr/isorr.hpp"
using namespace isorr;

auto dev = std::make_shared<MemoryImage>(std::move(bytes));
std::unique_ptr<Image> img;
std::string err;
if (!Image::open(dev, img, err)) { /* 处理错误 */ }

Stat st;
img->stat("/deep/l9/.../file", st);

std::vector<uint8_t> content;
img->readFile("/big.bin", content);

std::string target;
img->readLink("/link", target);
```

生成镜像：

```cpp
WriteNode root;
root.type = NodeType::Directory;
/* 填充 root.children（文件/目录/符号链接） */
WriteOptions opts;
MemoryImage image;
WriteStats stats;
writeImage(root, opts, image, stats, err);
```

## 构建与测试

```
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

- `test_roundtrip`：CE 链、多 Extent、12 层重定位、长名、符号链接全量往返。
- `test_negative`：CE 自环、CE 越界、PVD 字节序不一致、非法 NM、截断镜像。
- `test_sector_boundary`：120 条目跨扇区目录与零长度填充跳转。
