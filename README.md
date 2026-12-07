# Minix3 磁盘镜像静态安全准入库

这是一个仅依赖 C++17 标准库的静态检测库，用于在挂载不受信任的 Minix FS v3 分区镜像之前审计元数据。检测过程不调用挂载、内核解析器或外部文件系统工具。

## 检测范围

- 从镜像偏移 `1024` 解析 Minix3 超级块，校验魔数 `0x4D5A`、`s_ninodes`、`s_imap_blocks`、`s_zmap_blocks`、`s_firstdatazone`、`s_log_zone_size` 和 `s_blocksize`。
- 所有几何运算均使用带溢出检查的加法和乘法，并在任何越界访问之前验证镜像长度。
- 校验 inode 位图、zone 位图、inode 表和 data zone 的字节区间；这些区域不得互相重叠或超出镜像。
- 通过 inode 位图枚举活动 inode，遍历 7 个直接 zone 以及一、二、三级间接指针表。
- 捕获越界数据块、越界间接块、间接块自指、间接块环路，以及数据块/间接块被同一 inode 或不同 inode 重复引用。
- 遍历 64 字节目录项，校验 `.`、`..`、NUL 终止、保留名位置和路径穿越字符，并在目录图检测环路。
- 对特制的巨型稀疏文件或目录使用指针检查预算，避免检测器自身被元数据放大成拒绝服务。

Minix3 超级块本身没有 `s_zones` 字段。本库将镜像可用总块数/区数从镜像长度和 `s_blocksize`、`s_log_zone_size` 推导出来，并通过 `Inspection::totalBlocks` 与 `Inspection::totalZones` 暴露。

## 使用方式

```cpp
#include <minix_guard/minix_guard.h>

auto result = minix_guard::inspectFile("/path/to/disk.img");
if (!result.accepted()) {
  for (const auto& finding : result.findings) {
    // 记录 minix_guard::toString(finding.code)、finding.message 等。
  }
  // 拒绝挂载。
}
```

也可以直接审计内存中的镜像：

```cpp
auto result = minix_guard::inspect(imageBytes);
```

对外接口位于 `include/minix_guard/minix_guard.h`：

- `inspect(const std::uint8_t*, std::size_t)`
- `inspect(const std::vector<std::uint8_t>&)`
- `inspectFile(const std::string&)`
- `Inspection::accepted()`、`Inspection::contains(ErrorCode)`、`Inspection::summary()`

`Inspection::accepted()` 为 `true` 表示未发现任何静态违规，准入服务应仅在此情况下继续挂载。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

测试 `tests/minix_guard_tests.cpp` 内置二进制镜像构造器，直接生成 Minix3 超级块、位图、64 字节 inode 和目录项。覆盖合法直接块/一级间接/三级间接镜像，以及坏魔数、非法几何、元数据重叠、越界块号、间接自指与互环、数据块和间接块别名、目录环路、错误 `.`/`..`、超长未终止名称和路径穿越名称等畸形样本。

## 布局假设

- inode 位图从第 `2` 块开始，zone 位图紧随其后，inode 表紧随 zone 位图。
- inode 记录为 64 字节，文件数据区由 `s_firstdatazone` 开始。
- zone 表为 `s_blocksize / 4` 个 32 位区号；每个 inode 的前 7 个 zone 是直接块，后三个分别是一、二、三级间接表。
- 目录项为 64 字节：4 字节 inode 号加 60 字节名称。
