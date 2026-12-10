# tar_stream — 零依赖流式 TAR 解析库 (C++20)

面向容器镜像层校验与模型快照分发宿主的可嵌入 TAR 解析器。它是一个**纯头文件、零第三方依赖**的 C++20 推送式状态机：调用方把任意切分的字节流（逐字节、随机切片、整块）喂给 `tarstream::Parser`，解析器在条目边界通过 `Handler` 回调实时给出元数据与文件数据切片，并在首个违规位置返回带**绝对归档偏移**的错误。

## 核心能力

- **任意分片等价**：512 字节头在内部增量组装，HTTP 分块、`read()` 任意边界均不影响结果；逐字节 / 随机切片 / 512 整块 / 一次性喂入产出的元数据、载荷与错误偏移严格一致（测试中以差分方式强制校验）。
- **校验和双约定**：对头 512 字节增量累计无符号字节和与有符号 `char` 和（校验和字段按 8 个空格计入），任一匹配即通过；均不匹配时在头块起始偏移报 `invalid_checksum`。兼容 `%06o\0 `、`%07o\0`、空格填充等字段写法。
- **Base-256 大整数**：识别首字节高位 `0x80` 标记的 GNU Base-256 编码（首字节低 7 位为最高位），用于 `size/mtime/uid/gid/devmajor/devminor`；溢出 `uint64` 在头偏移报错。
- **PAX 生命周期**：
  - `x`（局部扩展头）的键值只作用于紧随其后的一个真实条目，条目结束即清除；连续 `x` 记录按顺序合并、后者覆盖。
  - `g`（全局扩展头）的属性表跨后续所有条目持久存在，新 `g` 记录合并覆盖。
  - 正确应用 `path`、`linkpath`、`size`、`uid/gid`、`mode`、`uname/gname`、`mtime/atime/ctime` 等覆盖；PAX `size` 同时驱动载荷 framing 与块填充。
  - 严格按 POSIX 记录语法 `<len> <key>=<value>\n` 解析，长度数字、分隔空格、`key=value`、结尾换行与越界长度均在**首个违例字节的绝对偏移**报 `pax_syntax`；保留有序记录（含重复键）与每条记录偏移。
- **GNU 稀疏映射**：支持 PAX `GNU.sparse.map="off,size,..."`（0.1）与有序 `GNU.sparse.offset/numbytes`（0.0），也识别 `GNU.sparse.realsize/size`。对负偏移、非十进制、奇数 token、`uint64` 溢出、超出声明载荷/逻辑尺寸、**区间重叠**分别在对应描述符 token 的绝对偏移报错；数据切片按映射 extents 的逻辑偏移实时投递，空洞即零。
- **截断与 EOF**：严格要求归档以两个连续全零 512 块结束。流在头中、载荷中、块填充中或仅见到**单个零块**时 `finish()` 报 `truncated`，偏移指向缺失结构的起点。
- **安全分析**：原样保留路径/链接目标（不做静默改写），并计算绝对路径、`..` 组件、符号链接词法逃逸等标志；`SecurityPolicy` 可在违规条目头偏移报 `unsafe_path`。配套 `tar_dump --extract` 默认拒绝逃逸路径/链接，稀疏文件用 `pwrite` + `ftruncate` 正确还原。
- **内存有界**：不缓存文件载荷；常驻内存仅为当前 512 头、当前 PAX 记录缓冲/属性表与全局 PAX 表。2 GiB 流式压测峰值 RSS 约 1 MiB（Release），512 MiB 在 ASan/UBSan 下约 26 MiB。

## 目录结构

```
include/tar_stream/tar_stream.hpp   # 库本体（单头文件，唯一需要包含的文件）
tar_stream.hpp                      # 根目录便捷 shim（-I 仓库根时可 #include "tar_stream.hpp"）
examples/tar_dump.cpp               # CLI：--check/--list/默认事件/--extract（安全+稀疏）
tests/tar_test_util.hpp             # 确定性 TAR 构造器、Trace 收集器、分片差分运行器
tests/test_tar_stream.cpp           # 16 个测试用例 / 184 项断言（含 240 组随机差分 + 120 组变异）
tests/tar_gen_fixtures.cpp          # 生成有效/畸形夹具到指定目录
tests/tar_stress.cpp                # 数 GiB 流式吞吐/RSS/哈希压测
tests/fuzz_tar.cpp                  # libFuzzer 入口 + 独立差分模糊驱动器
tools/gen_fixture.js                # 早期语义探测用 Node 夹具生成器（可选）
tools/oracle_crosscheck.sh          # 与系统 bsdtar/GNU tar 的交叉校验脚本
CMakeLists.txt                      # C++20、tar_stream INTERFACE、测试/CLI/压测/模糊目标
```

## 快速使用

```cpp
#include "tar_stream/tar_stream.hpp"

struct MyHandler : tarstream::Handler {
    void on_entry(const tarstream::EntryInfo& e) override {
        // e.name / e.typeflag / e.size / e.pax_local / e.sparse_map ...
    }
    void on_data(const tarstream::DataSlice& s) override {
        // s.logical_offset + s.bytes（span 仅在本次回调内有效）
        sink.write(s.bytes.data(), s.bytes.size());
    }
    void on_end() override { /* 两个零块已见到 */ }
};

MyHandler handler;
tarstream::Parser parser(handler);

while (/* 从 HTTP body / 文件读取任意长度 chunk */) {
    if (!parser.feed(chunk.data(), chunk.size())) {
        std::cerr << parser.last_error().to_string() << '\n'; // 含 kind 与绝对 offset
        break;
    }
}
parser.finish(); // EOF 信号；截断会在这里返回 false 并给出偏移
```

也可直接把 `include/tar_stream/tar_stream.hpp` 拷入任意 C++20 工程（无其他依赖）。CMake 工程链接 `tar_stream`（INTERFACE）即可获得 include 路径。

### 错误偏移契约

所有 `Error.offset` 均为相对归档首字节的 0 基绝对偏移，与喂入分片方式无关：

| 错误 | 偏移位置 |
| --- | --- |
| `invalid_checksum` / `invalid_octal` / `integer_overflow`（头字段） | 该 512 头块起点 |
| `pax_syntax` / `pax_value` | PAX 载荷内首个违例字节；记录级长度错误指向记录起点 |
| `sparse_map` / `sparse_range` | 映射值内出错 token（负号/数字/成对偏移）的绝对位置 |
| `sparse_overlap` | 与前一区间重叠的那个 extents 的 offset token 位置 |
| `truncated`（头/载荷/填充） | 缺失结构的起点；单零块时为缺失的第二个零块起点（等于截断后流长度） |
| `unsafe_path` | 被策略拒绝条目的头块起点 |

## 构建与测试

需要 C++20 编译器（已在 Apple Clang 21 / clang 与 CMake 4 下验证；Linux 上 GCC/Clang 同理）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CTest 覆盖：单元/差分套件、64 MiB 流式压测、夹具生成、`tar_dump` 的有效/畸形 CLI 冒烟（含逐字节与 7 字节切片）。

### ASan + UBSan 压测

```bash
cmake -S . -B build-asan -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE=Debug -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g -O1"
cmake --build build-asan -j
./build-asan/tar_stream_tests          # 181 项断言 + 随机/变异差分，零 sanitizer 诊断
ctest --test-dir build-asan --output-on-failure
./build-asan/tar_fuzz_stress --iterations 60000 --seed 987654321 <corpus-dir>
./build-asan/tar_stress --bytes 536870912 --chunk 131072
```

### 差分模糊

- `tar_fuzz_stress`（独立驱动，默认 CTest 跑 20000 组）对任意字节分别用 Whole / Byte / Fixed-7 三种喂入，比较完整规范迹（元数据、PAX 记录偏移、稀疏映射、重建载荷、错误 kind/offset/message）。
- 支持 libFuzzer 的工具链可 `-DTAR_STREAM_BUILD_FUZZER=ON` 构建 `tar_fuzz`（本环境的 CLT 未附带 `libclang_rt.fuzzer`，故使用独立驱动完成同等压测）。

### 数 GiB 内存压测

```bash
./build/tar_stress --bytes 2147483648 --chunk 65536 --rss-limit-mb 128
# 实测（本机）：2 GiB / 8.3 s / ~248 MiB/s，FNV-1a 载荷哈希与生产端独立预言一致，rss_max_mb=1
```

### 与系统 tar 交叉验证

```bash
bash tools/oracle_crosscheck.sh build   # 使用 bsdtar/libarchive 或 GNU tar 作为预言机
```

已验证：自构 PAX/稀疏/畸形夹具的退出码与错误类别、稀疏重建字节与 `bsdtar -xOf` 完全一致（含 `GNU.sparse.realsize` 的逻辑长度语义）、ustar 解包树一致、穿越符号链接被默认安全提取拒绝；并用 bsdtar 生成的 pax/ustar 真实归档（长名、120 KB 随机数据、符号链接、AppleDouble/扩展 PAX 键）通过三种喂入方式的差分检查与内容哈希比对。

## 设计说明

- 解析器是单趟状态机（`Header → Payload → Padding → Header`，外加 EOF 双零块与 Error/Done），不持有归档全局偏移表，也不按声明尺寸预分配。
- 数据切片 span 指向调用方缓冲区，回调同步执行；需要留存的 Handler 应自行拷贝（测试中的 `TraceHandler` 即如此）。
- PAX 原始载荷按条累积后一次性语法解析（其规模即 PAX 属性表本身），随后释放原始缓冲，仅保留有序记录与键值表。
- 库不做文件系统写入或路径规范化改写；`PathSafety` 与 `SecurityPolicy` 把策略选择权交给分发宿主，CLI 提供了一个安全提取参考实现。

## 验证状态

- Release 与 ASan+UBSan 两套构建均零编译告警；`tar_stream_tests` 16 用例 / 184 断言全部通过。
- CTest 12/12（Release 与 ASan 构建）；独立差分模糊累计 26 万+ 随机输入（含 6 万组 ASan/UBSan）无分歧、无 sanitizer 告警。
- 2 GiB Release 与 512 MiB ASan 流式压测通过，内存与当前条目/PAX 表相关。
- 与 bsdtar 3.5.3 / libarchive 3.7.4 的交叉校验全部通过。
