# CfbInspector — MS-CFB 结构完整性与对抗异常检测库

面向企业邮件网关 / 终端文档沙箱的纯 C++17 库，用于检测 Microsoft Compound
File Binary（MS-CFB `[MS-CFB]` v3/v4）容器（`.doc` / `.xls` / `.ppt` /
`.msi` 等）中的结构畸形与对抗构造。**零外部依赖**，仅使用 C++ 标准库；
所有缓冲区访问均做边界检查，所有扇区链 / 树遍历均带环路守卫，恶意样本
无法使解析器死循环或越界读。

## 检测能力

| 规则 | 实现要点 | 代表性缺陷码 |
| --- | --- | --- |
| Header 512B 强约束 | 魔数 `D0 CF 11 E0 A1 B1 1A E1`、字节序 `0xFFFE`、`(Major=3,Shift=9)` / `(Major=4,Shift=12)` 合法配对、`MiniShift=6`、`Cutoff=4096`、v3 `NumDirectorySectors=0`、保留字节、u64 偏移防溢出与缓冲边界 | `CFB-HDR-SIGNATURE` `CFB-HDR-BYTEORDER` `CFB-HDR-SHIFT-MIX` `CFB-HDR-MINISHIFT` `CFB-HDR-CUTOFF` `CFB-HDR-DIRSECTORS-V3` |
| DIFAT/FAT/MiniFAT 链与归属位图 | 完整解析头内 109 个 DIFAT 槽与后续 DIFAT 扇区链（每扇区末 u32 为下一 DIFAT 指针）；DIFAT 链环路/自引用/越界/保留值（`>=MAXREGSECT=0xFFFFFFFA` 的非法标记）；按需解码 FAT 段；FAT/MiniFAT 链环路、自环、越界、保留标记链接、链长 < `StreamSize`；全局物理扇区唯一归属位图（DIFAT/FAT/Directory/MiniFAT/MiniStream/Stream），冲突时报告扇区号与双方流路径 | `CFB-DIFAT-CYCLE` `CFB-DIFAT-OOR` `CFB-DIFAT-RESERVED` `CFB-FAT-CYCLE` `CFB-FAT-SELF` `CFB-FAT-OOR` `CFB-FAT-CHAIN-SHORT` `CFB-SECTOR-OVERLAP` `CFB-MINIFAT-CYCLE` `CFB-MINIFAT-OOR` |
| 目录项与红黑兄弟树 | 128B 目录项解析；UTF-16LE 名称长度 `<=64` 字节且 NUL 结尾；拒绝 `/ \ : !`；条目 0 必须为 `Root Storage`(type 5)；从 `Root.ChildID` 遍历 Left/Right 兄弟树，检测指针越界/指向空槽、节点环路、忽略大小写的同级重名、以及目录数组中有效但从根树不可达的**游离/隐藏流** | `CFB-DIR-NAMELEN` `CFB-DIR-NUL` `CFB-DIR-NAME-CHAR` `CFB-ROOT-INVALID` `CFB-TREE-PTR-OOR` `CFB-TREE-CYCLE` `CFB-TREE-DUPNAME` `CFB-DIR-ORPHAN` |
| MiniStream 分流边界 | `<4096` 流走 MiniFAT（64B mini 扇区）并校验 mini 扇区不越过 `Root.StreamSize` 声明的 MiniStream 边界、MiniFAT 表越界与 mini 链环；`>=4096` 流走主 FAT；v3 校验 `StreamSize` 高 32 位必须为 0，路由/长度一律使用完整 u64，防止 32 位截断绕过 | `CFB-MINIFAT-MISSING` `CFB-MINIFAT-OOR` `CFB-MINI-BOUNDARY` `CFB-MINI-CHAIN-SHORT` `CFB-MINISTREAM-SHORT` `CFB-V3-SIZE-HIGH32` |

每条 `CfbFinding` 都携带：缺陷枚举 `CfbDefect`、严重级别、稳定机器码
`code`、人类可读 `message`、`sector`（物理扇区号）、`entryIndex`（128B
目录项槽位索引）、`path`（流/存储路径）、`relatedPath`（重叠冲突的另一方
名称）与 `value`（坏指针/声明大小等数值）。`CfbReport` 还包含解码后的
`CfbHeaderInfo` 与全部 `CfbEntryInfo`（含路径、树指针、完整 64 位大小、
可达性标记以及安全抽取的流数据 `data`）。

## 目录结构

```
include/cfb/CfbInspector.h   公共 API（cfb 命名空间 + 全局别名）
include/CfbInspector.h        方便 `#include <CfbInspector.h>` 的转发头
src/CfbInspector.cpp         解析器 + 检测器实现（单文件、无外部依赖）
tests/cfb_image_builder.hpp  测试用 CFB 镜像动态构造器（合法 v3/v4 + 变异）
tests/test_cfb.cpp           自包含单元测试（自带极简断言框架 + main）
tools/cfb_inspect.cpp        命令行检查工具
CMakeLists.txt               静态库 + 测试 + CLI + CTest
```

## 构建与测试

要求 CMake >= 3.16 与支持 C++17 的编译器（Apple Clang / GCC / MSVC）。

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行测试二进制：`./build/cfb_tests`（全部通过时退出码 0）。

命令行工具：

```sh
./build/cfb_inspect /path/to/sample.doc
# 退出码：0=结构干净；1=发现异常/攻击特征；2=用法或输入不可读
```

> macOS 沙箱中若 `/usr/bin/ar` 垫片因未选择开发者目录而失败，CMake 会自动
> 回退使用 `/Library/Developer/CommandLineTools/usr/bin/ar`。

## API 用法

```cpp
#include "cfb/CfbInspector.h"
// 或 #include <CfbInspector.h>

int main() {
    std::vector<uint8_t> bytes = readFile("macro.doc");
    cfb::CfbReport report = cfb::CfbInspector::inspect(bytes);
    // 也可：cfb::CfbInspector::inspect(data_ptr, size)
    //       cfb::CfbInspector::inspectFile("macro.doc")

    if (!report.clean()) {                 // 存在 Error 级缺陷
        for (const cfb::CfbFinding& f : report.findings) {
            // f.code / f.defect / f.sector / f.entryIndex / f.path
            std::cerr << f.code << " " << f.message << "\n";
            if (f.defect == cfb::CfbDefect::SectorOwnershipConflict) {
                // f.sector 冲突扇区；f.path 与 f.relatedPath 为两个流
            }
            if (f.defect == cfb::CfbDefect::OrphanDirectoryEntry) {
                // f.entryIndex 为隐藏目录项索引；report.entryAt(...) 可取详情
            }
        }
    }

    const cfb::CfbEntryInfo* macro = report.entryByPath("/Macros/VBA");
    if (macro && macro->dataComplete) {
        // macro->data 为安全抽取的流字节（链遍历全程带边界与环路保护）
    }

    std::cout << report.formatText();     // 完整文本诊断
}
```

头文件在全局作用域提供 `CfbInspector` / `CfbReport` / `CfbFinding` /
`CfbDefect` 等别名，因此任务描述中的裸类名与 `cfb::` 限定写法都可用。

## 对抗样本覆盖

`tests/test_cfb.cpp` 通过 `tests/cfb_image_builder.hpp` 在内存中动态构造
合法 v3（512B 扇区）与 v4（4096B 扇区）镜像（含嵌套存储、MiniStream、
MiniFAT、主 FAT 大流、空流、UTF-16 名称与红黑兄弟链），并在此基础上
生成完整对抗样本，断言对应缺陷码、扇区号、目录项索引与流路径：

- 合法 v3 / v4 镜像：零 Error，全部流字节往返一致，全部条目可达；
- FAT 链闭环 / 自环、链长小于 `StreamSize`；
- DIFAT 越界扇区、DIFAT 保留值、DIFAT 扇区链自引用闭环；
- 两个流共享同一物理扇区（双视图），并验证被覆盖流抽取到对方数据；
- MiniFAT 表越界（mini 扇区 id 超表长）与 mini 扇区越过 Root MiniStream
  边界；
- 目录红黑树自环指针、兄弟指针越界；
- 同级名称忽略大小写重名；
- 目录数组中不可达的隐藏游离流（仍完成链归属与数据抽取）；
- v3/v4 `SectorShift` 与 `MajorVersion` 混配（两个方向 + 直接改 Shift）；
- 坏魔数、短头、坏字节序、MiniShift/Cutoff 非法、v3 目录扇区数非 0、
  保留字节非零、非法文件名字符、名称长度/NUL 异常、Root 类型错误、
  v3 `StreamSize` 高 32 位非零；
- 空输入 / 不存在文件等 I/O 边界。

测试还在 AddressSanitizer + UndefinedBehaviorSanitizer 下运行通过，
并对 30 万次随机/变异/截断输入与定向 FAT 破坏做过模糊测试，无崩溃、
无越界、无死循环。

## 设计说明

- 扇区到文件偏移采用 MS-CFB 标准映射 `offset(sid) = (sid + 1) * SectorSize`
  （v4 头 512B 后按 4096B 块零填充），所有偏移以 u64 计算并先做边界校验。
- FAT 采用按需段解码：`DIFAT[k]` 为第 k 个 FAT 段的物理扇区，段内第 j
  项对应扇区号 `k * (SectorSize/4) + j`，避免为畸形大文件物化完整 FAT。
- 每条链遍历维护 `seen` 集合，复杂度 O(链长) 且必然终止；归属位图与链
  遍历同步构建，冲突即时报告。
- 解析器不抛异常穿过公共 API（顶层捕获 `std::exception` 并转为
  `CFB-INTERNAL` finding），适合嵌入网关热路径。
