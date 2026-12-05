内容安全网关在将用户上传的 HEIF/AVIF 静态图像送入图像转码集群前，必须先对 ISO Base Media File Format（ISO/IEC 23008-12）封装元数据执行解析前静态漏洞检测，拦截可触发解码器堆溢出、无限递归或像素缓冲分配炸弹的畸形镜像。为 C++17 媒体准入服务编写可嵌入的 HEIF 容器静态检测库，仅依赖标准库，输出结构化漏洞诊断结果。

二进制容器规范：大端 Box 结构由 4 字节 `size`（为 1 时紧随 8 字节 `largesize`，为 0 表示延伸至文件尾）与 4 字节 `type` 组成，FullBox 另含 1 字节 `version` 与 3 字节 `flags`。核心结构包括顶层 `ftyp`（核对品牌如 `mif1`/`heic`/`avif`）、`meta` FullBox 及其子盒：`hdlr`（处理器类型须为 `pict`）、`pitm`（主图像项 ID）、`iinf`/`infe`（项信息表，含 `item_id` 与 `item_type` 如 `hvc1`/`grid`/`iovl`/`iden`）、`iloc`（项位置表，支持 `version` 0/1/2、`construction_method` 0=文件偏移/1=idat 偏移、`offset_size`/`length_size`/`base_offset_size`/`index_size` 与多 Extent 切片）、`iref`（项引用表，含 `dimg` 衍生图、`thmb` 缩略图、`auxl` 辅助图）、`iprp`/`ipco`/`ipma`（属性容器与项属性关联，含 `ispe` 宽高属性）以及 `idat`/`mdat` 载荷盒。

攻击模型与漏洞检测不变量：针对恶意 HEIF 文件的真实攻击面，检测库须强制拦截：（1）Box 尺寸小于头部最小长度、子盒越出父盒边界、或 `largesize` 发生 64 位加法回绕；（2）`iloc` 中字段宽度（`offset_size` 等）取非 `{0, 4, 8}` 非法值、任一 Extent 的 `base_offset + extent_offset + extent_length` 溢出或超出文件/`idat` 边界，或指向 `meta` 元数据区内部造成元数据与载荷重叠；（3）`iref` 中的 `dimg`/`thmb`/`auxl` 引用指向不存在的 `item_id`，或衍生图像（`grid`/`iovl`/`iden`）构成自引用/循环有向图（无限递归崩溃）或嵌套深度超过安全上限；（4）`grid` 衍生图载荷声明的 `rows * columns` 与 `dimg` 实际引用数不匹配，或 `output_width * output_height` 及 `ispe` 声明像素数超过安全内存预算（像素分配炸弹）；（5）`ipma` 属性索引越界（指向不存在的 `ipco` 条目）或 `pitm` 主图像 ID 缺失。

验证要求：提供构建配置与自包含单元测试，验证合法单图与合法 2x2 `grid` 衍生图 HEIF 容器样本（零误报放行），以及覆盖 Box 越界回绕、`iloc` 偏移重叠/越界、`iref` 衍生引用环路、`grid` 像素分配炸弹与 `ipma` 越界索引等恶意样本的精准检出。

---

# heif_guard — HEIF/AVIF 容器静态准入检测库

上述任务的完整实现。C++17、**仅依赖标准库**、不解码任何图像载荷；所有尺寸/计数字段均经边界与溢出校验，图分析使用迭代算法，检测器自身不会被畸形输入触发越界读、超大分配或无限递归。

## 目录结构

- `include/heif_guard/heif_guard.hpp` — 公开 API：`inspect()` / `inspect_file()` / `Report` / `Diagnostic` / `Limits` / `to_json()`。
- `src/byte_reader.hpp` — 大端、带失败锁存的边界检查读取器与 `uint64` 溢出运算。
- `src/box_tree.hpp` / `src/box_tree.cpp` — ISO BMFF Box 树遍历（大端 Box/FullBox、`size=1` largesize、`size=0` 到尾、父盒边界）。
- `src/analyzer.cpp` — 语义检测：`ftyp/hdlr/pitm/iinf/infe/iloc/iref/iprp/ipco/ipma/ispe/idat/mdat/grid` 全部不变量。
- `src/heif_guard.cpp` — API 实现、诊断码元数据与 JSON 序列化、文件读取。
- `tools/heif_guard_cli.cpp` — 命令行扫描器 `heif-guard`（文本/JSON，策略参数，标准退出码）。
- `tools/make_fixtures.cpp` — 把全部合法/恶意样本写成 `.heif` 文件的夹具生成器。
- `tests/heif_sample_factory.hpp` — 内存样本工厂（大端 Box 构造器 + 23 个场景）。
- `tests/test_heif_guard.cpp` — 自包含单元测试（自带极简 CHECK/TEST_CASE 框架，31 个用例 / 1181 条断言，含前缀截断与随机变异 fuzz）。
- `tests/cli_fixture_check.sh` — 生成夹具并端到端校验 CLI 退出码与 JSON 码。
- `CMakeLists.txt` — 静态库 `heif_guard`、测试 `heif_guard_tests`（注册 CTest）、CLI 与夹具工具。

## 构建与测试

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

也可直接运行测试二进制：`./build/heif_guard_tests`。

可选的内存安全验证（已在本机执行通过，ASan+UBSan 零报告）：

```sh
cmake -S . -B build-asan -DHEIF_GUARD_ENABLE_SANITIZERS=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build-asan -j
ASAN_OPTIONS=detect_leaks=0 ./build-asan/heif_guard_tests
```

> 沙箱 macOS 环境中 `/usr/bin/ar` 可能是无法解析开发者目录的 xcode-select 垫片；`CMakeLists.txt` 会自动优先使用 `/Library/Developer/CommandLineTools/usr/bin/ar`（或 Xcode 工具链中的 `ar`）。

## 命令行用法

```sh
./build/heif-guard path/to/image.heif                 # 文本诊断；放行 exit 0，拦截 exit 1
./build/heif-guard --json image.heif                   # 结构化 JSON
./build/heif-guard --max-pixels=40000000 --max-depth=8 image.heif
./build/heif_guard_make_fixtures build/fixtures        # 生成全部样本文件
```

退出码：`0` 准入（无 Error/Critical）；`1` 已分析但检出漏洞；`2` 用法或文件 I/O 错误。Warning（如未知品牌）不阻止准入。

## 库 API 示例

```cpp
#include "heif_guard/heif_guard.hpp"

heif_guard::Limits limits;                 // 可选：像素预算/派生深度/Box 上限
heif_guard::Report report = heif_guard::inspect(bytes.data(), bytes.size(), limits);

if (!report.admissible) {
  for (const heif_guard::Diagnostic& d : report.diagnostics) {
    // d.code / d.code_text / d.severity / d.message / d.location
    // d.offset / d.length / d.item_id
  }
  std::string json = heif_guard::to_json(report);
}
```

`heif_guard::inspect_file(path, limits)` 可直接读取文件；`Report::has(code)` / `count(code)` / `find(code)` 便于策略层断言。

## 检测不变量与诊断码

所有攻击码均为 `error` 级并使 `admissible=false`；码值在 `include/heif_guard/heif_guard.hpp` 中固定。

| 不变量 | 诊断码（`code_text`） |
| --- | --- |
| Box 头部不足 8 字节 | `HEIF_TRUNCATED_BOX_HEADER` |
| `size < 8` 或 `largesize < 16` | `HEIF_BOX_SIZE_TOO_SMALL` / `HEIF_LARGE_SIZE_TRUNCATED` |
| `largesize`/`size` 加法 64 位回绕 | `HEIF_LARGE_SIZE_WRAP` / `HEIF_BOX_END_OVERFLOW` |
| Box 末端超出文件 | `HEIF_BOX_DECLARED_END_BEYOND_FILE` |
| 子盒越出父盒边界 | `HEIF_CHILD_BOX_OUT_OF_PARENT` |
| 缺少 `ftyp`/品牌不在 mif1/heic/avif 家族 | `HEIF_FTYP_MISSING` / `HEIF_FTYP_BRAND_UNRECOGNIZED`(warning) |
| 缺少 `meta`/`hdlr` 非 `pict`/缺少 `pitm` | `HEIF_META_MISSING`、`HEIF_HDLR_MISSING`、`HEIF_HDLR_HANDLER_NOT_PICT`、`HEIF_PITM_MISSING` |
| `pitm` 主 ID 无 `infe` | `HEIF_PITM_ITEM_NOT_FOUND` |
| `iinf`/`infe` 截断、重复 item_id、计数不符 | `HEIF_IINF_TRUNCATED`、`HEIF_INFE_TRUNCATED`、`HEIF_DUPLICATE_ITEM_ID`、`HEIF_IINF_COUNT_MISMATCH`(warning) |
| `iloc` 版本非 0/1/2、宽度非 `{0,4,8}` | `HEIF_ILOC_VERSION_UNSUPPORTED`、`HEIF_ILOC_BAD_FIELD_WIDTH` |
| Extent `base+offset+length` 溢出 | `HEIF_EXTENT_OVERFLOW` |
| method 0 越出文件 | `HEIF_EXTENT_OUT_OF_FILE` |
| method 1 越出 `idat` 载荷 / 缺 `idat` | `HEIF_EXTENT_OUT_OF_IDAT`、`HEIF_IDAT_MISSING_FOR_IDAT_METHOD` |
| Extent 落入 `meta` 元数据区（与载荷别名） | `HEIF_EXTENT_OVERLAPS_META` |
| `iref` 的 `dimg/thmb/auxl` 指向不存在 item | `HEIF_IREF_TARGET_MISSING`（及 `HEIF_IREF_SOURCE_MISSING`） |
| 衍生图自引用 / 有向环 / 嵌套超上限 | `HEIF_IREF_SELF_REFERENCE`、`HEIF_IREF_CYCLE`、`HEIF_IREF_DEPTH_EXCEEDED` |
| `grid` 的 `rows*columns` 与 dimg 引用数不符 | `HEIF_GRID_TILE_COUNT_MISMATCH` |
| `grid` 输出像素 / `ispe` 像素超预算 | `HEIF_GRID_PIXEL_BUDGET_EXCEEDED`、`HEIF_ISPE_PIXEL_BUDGET_EXCEEDED` |
| `ipma` 属性索引越出 `ipco`（1-based） | `HEIF_IPMA_PROPERTY_INDEX_OUT_OF_RANGE` |

默认安全策略（`heif_guard::Limits`，可按服务调整）：单图像素上限 `40,000,000`（约 40MP，RGBA 约 160MiB）；衍生链深度上限 `8`；Box 数上限 `65,536`。

## 验证覆盖矩阵

CTest 两个用例：`heif_guard_unit_tests`（31 用例）与 `cli_fixture_check`（23 个夹具的端到端退出码/JSON 校验）。当前实测：

- 合法样本 `valid_single.heif`（ftyp=mif1+heic、hdlr=pict、pitm=1、iinf/hvc1、iloc v0 method0→mdat、iprp/ipco/ispe+hvcC、ipma）与 `valid_grid_2x2.heif`（grid id=10，2×2=4 个 hvc1 瓦片，dimg 10→1..4，grid 描述符 256×256，ispe/ipma 关联完整）均 **0 诊断放行**；另有 `valid_single_idat.heif` 覆盖 iloc v1 + construction_method=1 的 idat 布局。
- 恶意样本每个都被**唯一精准命中**目标码（见 `build/fixtures/` 或测试）：Box 过小/越界/`largesize` 回绕/子盒越父；iloc 非法宽度/算术溢出/越文件/重叠 meta/越 idat；iref 缺失目标（dimg+thmb）/自环/两节点环/20 层深度链；grid 瓦片数 6≠4；grid 70000² 与 ispe 200000² 像素炸弹；ipma 索引 5 与 0 越界；pitm 缺失与主 ID=777 缺失。
- 健壮性：合法样本全部前缀（0..文件长度）解析不崩溃；300 次变异（截断/翻转/插入/追加）+ 200 段随机垃圾输入在 ASan+UBSan 下无越界/未定义行为。

## 设计要点

- **Fail-closed 但尽量收集**：结构遍历在边界不可信时停止该层扫描；语义解析对每个字段组检查 `ByteReader::failed()`，单个恶意字段不会导致越界读或中断整条流水线。
- **不按声明尺寸分配**：库内不依据 `size`/`count`/像素数分配图像缓冲；像素数仅做 `uint64` 乘加与预算比较。
- **溢出安全**：所有端点计算使用 `checked_add_u64`/`checked_mul_u64`；`largesize` 回绕按攻击特征直接检出。
- **图分析迭代化**：dimg 衍生图的环检测（三色 DFS）与最长链 DP 均为显式栈，避免恶意深链导致检测器自身栈溢出。
- **可嵌入**：单一静态库 + 一个公开头文件，无第三方依赖；诊断为稳定枚举码 + 机器 token + 人类可读消息 + Box 路径/偏移坐标，便于网关日志、指标与策略编排。
