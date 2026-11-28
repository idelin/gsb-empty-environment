# rar5guard

嵌入式 RAR 5.0 归档准入审计静态库。在解压任何不可信 `.rar` 之前，直接对原始
二进制块流执行头部完整性、路径安全与文件系统重定向逃逸审计，拦截构造恶意的
RAR5 归档。零第三方依赖，仅使用 C++17 标准库，CRC32 为自行实现的 IEEE-802.3
查表算法。

## 构建

需要 C++17 编译器与 CMake >= 3.16：

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

库目标 `rar5_guard` 以 `-std=c++17 -Wall -Wextra -Wconversion -Werror`
零告警编译，产出静态库 `librar5_guard.a`。测试目标 `rar5_guard_tests`
内置轻量断言框架，无需任何外部测试依赖。

若环境的 `ar` 是需要 `xcode-select` 的垫片，可显式指定真实归档工具：

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## 公共接口

头文件 `include/rar5guard/rar5_guard.h`：

- `Audit(const uint8_t*, size_t, AuditPolicy)`：审计完整内存镜像。
- `Audit(const std::vector<uint8_t>&, AuditPolicy)`：向量重载。
- `Audit(std::istream&, AuditPolicy)`：流式读取（分块载入后审计）。
- `Crc32(...)`：IEEE CRC32（多项式 `0xEDB88320`，初值/异或 `0xFFFFFFFF`）。

`AuditReport` 携带 `AuditStatus`、全部条目 `EntryInfo`、累计解压字节数与块数。
任何非 `AuditStatus::kOk` 都表示该归档必须被拒绝；`entries` 在出错时清空。
`AuditPolicy` 可调整压缩比阈值、累计解压上限、是否核验存储文件 CRC 以及是否
强制最短 VINT 编码。

## 审计能力

### 1. 签名、VINT 与通用块头

- 校验 8 字节签名 `52 61 72 21 1A 07 01 00`。
- 严格 RAR5 VINT：最多 10 字节，每字节低 7 位小端拼接、最高位为延续位；
  拒绝超过 10 字节、第 10 字节高位溢出、流截断以及非最短（非规范）编码。
- 顺序解析块：4 字节 `HeaderCRC32`、VINT `HeaderSize`、`HeaderType`
  （1 Main / 2 File / 3 Service / 4 Encryption / 5 End）、`HeaderFlags`、
  可选 `ExtraAreaSize` 与 `DataSize`。
- 对每个块重算 `CRC32(HeaderSize VINT .. 头部末尾)` 并与 `HeaderCRC32`
  比对，拒绝任何篡改；校验长度溢出、`ExtraAreaSize` 越界以及缺失
  EndOfArchive 的截断归档。

### 2. File Header 路径安全与压缩炸弹

- 拦截 `..` 父目录穿越、绝对路径（`/`、`\`、`C:` 盘符）、NTFS ADS 冒号注入
  （如 `doc.pdf:evil.exe`）以及 NUL/控制字符。
- 同名多义性检测：按 Windows 语义对每个路径分量去除末尾空格与点号并忽略
  大小写，规范化键重复即拒绝（覆盖 CVE-2023-38831 类目录/文件同名欺骗）。
- 压缩炸弹：单文件 `UnpackedSize / DataSize` 超阈值，或累计解压字节超上限。
- 对 Method 0 存储文件，实测正文 CRC32 并与 `DataCRC32` 比对。

### 3. Extra Area REDIR 链接逃逸

- 解析 Extra Area 全部 TLV 子记录，重点处理 File System Redirection
  （Type `0x05`）：Unix 符号链接(1)、Windows 符号链接(2)、Junction(3)、
  硬链接(4)、文件拷贝(5)。
- 目标路径词法归约后不得逃逸解压根、不得为绝对路径或跨盘符路径。
- 维护虚拟符号链接表，后续条目若经前序目录符号链接/Junction 解析后越界，
  或形成链接环，一律拒绝。

## 目录结构

```
include/rar5guard/rar5_guard.h   公共 API、错误码与策略
src/crc32.cpp                    IEEE CRC32 与状态名
src/rar5_guard.cpp               VINT、块解析、路径/链接/炸弹审计
tests/test_helpers.*             RAR5 归档合成器（仅测试使用）
tests/test_rar5_guard.cpp        单元测试
```
