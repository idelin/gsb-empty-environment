# ADFS FileCore E/F 静态漏洞检测库

零外部依赖的 C++17 静态库，用于在宿主挂载遗留 Acorn RISC OS ADFS（FileCore E/F 新映射格式）镜像前，直接解析小端磁盘结构并返回结构化缺陷列表。库只读取调用方提供的字节缓冲，不执行镜像中的任何代码，也不依赖第三方测试框架或网络。

## 能力范围

- 解析固定引导块 `0xC00–0xDFF`：
  - 最后一字节为 8 位进位折叠校验和；
  - Disc Record 位于引导块内偏移 `0x1C0`，长度 60 字节；
  - 读取 `log2secsize`、`idlen`、`log2bpmb`、`nzones`、`zone_spare`、`root`、`disc_size` 等字段。
- 按 FileCore 规则核对每个 Zone 4 字节头部：
  - `zone_check`：四路进位折叠校验；
  - `free_link`：头部偏移 1–2 的 15 位位偏移；
  - `cross_check`：全部 Zone 头部第 3 字节异或必须为 `0xFF`。
- 按 LSB-first 位流解码 Zone Map：
  - 每个片段先读取 `idlen` 位片段编号，再从 `idlen` 后查找终止比特 `1`；
  - `0` 为空闲、`1` 为坏块、`2` 为根/映射区、`>=3` 为文件或目录对象；
  - 检测终止位缺失、free-link 越界、free-link 闭环和分配区间别名。
- 解析 2048 字节 F 格式目录块：
  - 首部 5 字节为序号 + `Hugo`/`Nick`；
  - 尾部 41 字节包含匹配序号、首尾魔数、父目录 3 字节地址和目录校验字节；
  - 26 字节目录项按 `10 名称 + 4 load + 4 exec + 4 length + 3 indirect address + 1 attributes` 解析；
  - 3 字节间接地址拆为 `fragment_id = raw >> 8` 与 `sector_offset = (raw & 0xFF) ? (raw & 0xFF) - 1 : 0`。
- 递归遍历目录并检测：
  - 首尾魔数或序号不一致；
  - 目录校验字错误；
  - 文件名包含 `/` 或 `\`；
  - 间接地址指向未知/空闲/坏块片段或超出片段链；
  - 目录嵌套成环；
  - 多个目录对象别名引用同一物理片段/分配区间。

## 构建与测试

需要 CMake >= 3.16 和支持 C++17 的编译器。标准构建命令：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/adfs_tests
```

在 macOS 受限环境中，如果 `/usr/bin/ar` 是失效的 Xcode 垫片，CMake 会回退到 `/Library/Developer/CommandLineTools/usr/bin/ar`；也可以显式把 Command Line Tools 的 `bin` 放到 `PATH` 前面。

测试不依赖 GoogleTest，使用仓库内的轻量断言。`tests/test_adfs_audit.cpp` 会构造自洽的 256 KiB 夹具，并覆盖：

- 合法镜像零误报；
- 引导块校验篡改；
- Zone check 与 cross-check 篡改；
- 位级 `free_link` 成环和越界；
- 终止位缺失；
- 片段别名；
- `Hugo`/`Nick` 双魔数失配；
- 目录闭环；
- `/`、`\` 非法文件名分隔符；
- 间接地址引用未分配或坏块片段；
- 目录校验篡改。

Sanitizer 验证可使用：

```sh
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-san --target adfs_tests -j4
./build-san/adfs_tests
```

## 库用法

```cpp
#include <adfs/audit.hpp>

#include <cstdint>
#include <fstream>
#include <vector>

std::vector<std::uint8_t> read_image(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(stream),
                                     std::istreambuf_iterator<char>());
}

int main() {
    std::vector<std::uint8_t> image = read_image("legacy.adf");
    adfs::AuditOptions options;
    adfs::AuditResult result = adfs::audit_image(image, options);

    for (const adfs::Defect& defect : result.defects) {
        std::cerr << defect.code_name << ' ' << defect.message << '\n';
    }
    return result.clean() ? 0 : 1;
}
```

链接 `adfs_audit` 静态目标即可。主要入口：

- `adfs::audit_image(const std::vector<std::uint8_t>&, AuditOptions)`
- `adfs::audit_image(const std::uint8_t*, std::size_t, AuditOptions)`
- `adfs::boot_checksum`
- `adfs::zone_checksum`
- `adfs::directory_checksum`
- `adfs::make_layout`

`AuditResult` 同时返回解析出的 Disc Record、Zone、Fragment、Directory 和结构化 `Defect` 列表；每个缺陷包含稳定代码名、严重级别、镜像偏移、Zone/片段编号、目录路径和人类可读消息。

## 命令行

```sh
./build/adfs_audit_cli legacy.adf
./build/adfs_audit_cli --json legacy.adf
./build/adfs_audit_cli --fail-on-defect legacy.adf
```

## 实现说明

本库优先保证恶意输入下的内存安全和可复现检测：所有磁盘访问都经过边界检查，位流解码有步数与边界上限，目录遍历有节点数和环访问集合限制。内置测试夹具按照公开 FileCore/ADFS 结构和 Linux `fs/adfs` 的校验/解码规则生成合法基线，再对单个结构做定向变异，因此既能验证检测命中，也能验证合法基线不会产生噪声。
