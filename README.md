# omf386 — Intel OMF-386 原始字节流静态漏洞检测库

面向遗留工控固件链接器前置审查宿主的纯 C++17（仅标准库）Intel
OMF-386（80386 Object Module Format）解析与恶意载荷阻断组件。按小端序
逐条解析变长记录帧，维护完整的 1-based 索引表，递归展开带嵌套重复块的
LIDATA，并对段写入与 FIXUPP 修补区间做越界/重叠/线程/索引一致性检查，
输出机器可读的结构化漏洞清单（JSON）与可直接嵌入宿主的静态库 API。

原始任务需求全文存档于 [`docs/TASK.md`](docs/TASK.md)。

## 能力一览

- **帧解析**：`类型(1) + 长度(16,LE) + 载荷(N) + 校验和(1)`；校验
  `类型+长度+载荷+校验` 的模 256 和为零；长度越出文件尾、帧头截断均
  直接告警并安全停止帧遍历。
- **模块骨架校验**：首记录必须是 `THEADR(0x80)`/`LHEADR(0x82)`，末记录
  必须是 `MODEND(0x8A)`/`MODEND32(0x8B)`，帧按长度精确消费、无残留字节。
- **索引表（全部 1-based）**：
  - `LNAMES(0x96)` 名称表（多条 LNAMES 顺序追加，索引全局递增）；
  - `SEGDEF(0x98)`/`SEGDEF32(0x99)` 段表：解析 ACBP 的 A 对齐字段、
    C 组合字段、B 大段扩展位、P(Use32/D-B) 位与段长（含 B 作为长度
    高位的 64KiB/4GiB 约定），并解析三个名称索引；
  - `GRPDEF(0x9A)` 组表：组名索引 + 每个成员 `0xFF + 段索引`；
  - `EXTDEF(0x8C)`/`COMDEF(0x8E)` 外部符号表（规范要求这些记录共享
    同一外部索引空间）与 `PUBDEF(0x90)`/`PUBDEF32(0x91)` 公共符号表。
- **数据记录**：`LEDATA(0xA0)`/`LEDATA32(0xA1)` 与
  `LIDATA(0xA2)`/`LIDATA32(0xA3)`；LIDATA 按规范的递归 DataBlock 文法
  解析（`RepeatCount` + `BlockCount`；`BlockCount==0` 为叶子
  `[patternLen:u8][pattern]`，否则后跟 `BlockCount` 个递归子块）。
- **重定位记录**：`FIXUPP(0x9C)`/`FIXUPP32(0x9D)`，逐条解析 THREAD
  子记录（4 目标线程槽 + 4 帧线程槽，可重定义、跨记录保持）与显式
  FIXUP 子记录（LOCAT 的 10 位偏移/LOC 类型/M 位、FIXDAT 的 T/F/P 与
  方法字段、可选 Frame/Target 索引与 2/4 字节位移）。
- **攻击阻断规则**（详见[漏洞码表](#漏洞码表)）：校验和/长度异常、
  LIDATA 深度超限、重复计数连乘的 64 位溢出、展开内存炸弹、段写入越界、
  同段重叠覆盖、FIXUPP 孤立、线程槽未初始化、段/组/外部索引越界、
  修补区间越出前导数据边界（宽度 1/2/4/6）、多修补重叠覆写。
- **安全实现**：解析全程边界检查、无异常穿越、LIDATA 展开只做
  `uint64_t` checked 算术与计数、**绝不按重复计数分配/物化展开缓冲区**、
  递归深度有上限；随机/截断/变异输入下经 ASan+UBSan 与 300 轮模糊测试。

## 目录结构

```
include/omf386/omf.hpp   # 公共 API：ScanReport/Finding/ScanOptions/scan_*
src/omf.cpp              # 帧遍历、记录解析、表维护、全部检测规则
src/omf_json.cpp         # 结构化 JSON 序列化
tools/omfscan.cpp        # 命令行扫描器（JSON/文本）
tools/gen_samples.cpp     # 样本夹具生成器
tests/omf_builder.hpp    # 测试用 OMF 镜像构造器（规范编码）
tests/test_omf.cpp       # 17 个测试用例 / 1614 项断言
samples/*.omf             # 1 个干净模块 + 6 个恶意样本（omfgen 生成）
docs/TASK.md             # 原始任务需求存档
CMakeLists.txt           # omf386 静态库 + omfscan + omfgen + 单元测试/CTest
```

## 构建与测试

仅需 C++17 编译器与 CMake ≥ 3.16，无任何第三方依赖：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

预期：`omf386_unit_tests`（17 用例）与 9 个 CTest 用例全部通过。

> macOS 沙箱注意：若 `/usr/bin/ar` 是依赖 `xcode-select` 的失效 shim，
> `CMakeLists.txt` 会自动改用 `/Library/Developer/CommandLineTools/usr/bin/ar`
> 与 `ranlib`；Linux/正常 Xcode 环境不受影响。

重新生成样本：

```sh
./build/omfgen samples
```

## 命令行用法

```sh
./build/omfscan [--json|--text] [--max-depth N] [--max-expanded-bytes N] <omf-file|->
```

- 默认输出结构化 JSON 到 stdout；`--text` 输出人类可读清单。
- `-` 表示从 stdin 读取原始字节流。
- `--max-depth`：LIDATA 嵌套 DataBlock 深度上限（默认 64，根块深度为 1）。
- `--max-expanded-bytes`：单个 LIDATA 根块精确展开字节数策略阈值
  （默认 64 MiB；算术仍为 64 位 checked，溢出单独报错）。
- 退出码：`0` 无 Error/Critical 发现；`1` 发现漏洞；`2` 用法或读文件错误。

快速验证随库样本：

```sh
./build/omfscan samples/valid_module.omf          # status=clean, exit 0
./build/omfscan --text samples/mal_lidata_bomb.omf
./build/omfscan samples/mal_thread.omf | node -e 'let s="";process.stdin.on("data",d=>s+=d).on("end",()=>console.log(JSON.parse(s).findings.map(f=>f.code)))'
```

JSON 报告顶层字段：`schema`（`omf386-scan/1`）、`status`
（`clean`/`vulnerable`/`vulnerable_critical`）、`summary`、`findings[]`
（`code`、`severity`、`message`、`record_index`、`file_offset`、
`record_type`、`details`）以及 `tables`（`lnames/segments/groups/
externals/publics/writes/patches/threads`）。

## 库集成

作为静态库嵌入审查宿主：

```cmake
add_subdirectory(path/to/omf386-workspace)   # 或 FetchContent/安装后 find_package
target_link_libraries(review_host PRIVATE omf386)
target_include_directories(review_host PRIVATE path/to/omf386-workspace/include)
```

最小调用示例：

```cpp
#include "omf386/omf.hpp"

omf386::ScanOptions options;          // 可调深度/展开上限
omf386::ScanReport report = omf386::scan_file("firmware.o", options);

if (!report.clean()) {               // 存在 Error/Critical 发现
    for (const auto& f : report.findings) {
        // f.code_name 稳定字符串，如 "OMF_FIXUPP_PATCH_OVERLAP"
        // f.details 含 offset/width/index/table_size 等结构化字段
    }
    std::string json = report.to_json();   // 可直接落审计日志/上报
}
// report.segments / groups / externals / threads / patches ... 可用于深度审查
```

也可直接扫描内存流：`omf386::scan_bytes(data, size, options)` 或
`omf386::scan_bytes(const std::vector<std::uint8_t>&, options)`。

## 漏洞码表

| 稳定 code | 级别 | 触发条件 |
| --- | --- | --- |
| `OMF_EMPTY_INPUT` | Critical | 输入为空 |
| `OMF_TRUNCATED_FRAME_HEADER` | Error | 不足 3 字节帧头 / 尾部残留 |
| `OMF_RECORD_LENGTH_PAST_EOF` | Critical | 16 位长度声明的帧超出文件尾 |
| `OMF_BAD_CHECKSUM` | Error | 记录模 256 和不为零 |
| `OMF_UNEXPECTED_FIRST_RECORD` | Critical | 首记录非 THEADR/LHEADR |
| `OMF_UNEXPECTED_LAST_RECORD` | Critical | 末记录非 MODEND/MODEND32 |
| `OMF_RECORD_PAYLOAD_TRUNCATED` | Error | 记录载荷字段读取越界 |
| `OMF_NAME_INDEX_OOB` | Error | SEGDEF/GRPDEF/PUBDEF 引用不存在的 LNAMES 索引 |
| `OMF_SEGMENT_INDEX_OOB` / `OMF_GROUP_INDEX_OOB` / `OMF_EXTERNAL_INDEX_OOB` | Critical | 数据/组/重定位引用越界的段、组、外部符号索引 |
| `OMF_GRPDEF_MEMBER_TYPE_INVALID` | Warning | GRPDEF 成员类型字节非 `0xFF` |
| `OMF_LIDATA_MALFORMED` | Error | LIDATA 递归块流截断/结构不一致 |
| `OMF_LIDATA_DEPTH_EXCEEDED` | Critical | 嵌套重复块深度超过 `max_lidata_depth` |
| `OMF_LIDATA_COUNT_OVERFLOW` | Critical | 重复计数连乘/子块求和超出 64 位 |
| `OMF_LIDATA_EXPANSION_BOMB` | Critical | 精确展开量超过 `max_lidata_expanded_bytes` |
| `OMF_DATA_WRITE_OUT_OF_SEGMENT` | Critical | `偏移+展开长度` 越过 SEGDEF 声明段长 |
| `OMF_DATA_OVERLAP_WRITE` | Critical | 同一段内多条数据写入区间相交覆盖 |
| `OMF_FIXUPP_ORPHAN` | Critical | 含显式 Fixup 子记录的 FIXUPP 前无任何数据记录（纯 THREAD 记录合法） |
| `OMF_FIXUPP_UNINITIALIZED_THREAD` | Critical | Fixup 的 T/F 引用从未定义的目标/帧线程槽（0–3） |
| `OMF_FIXUPP_INDEX_OOB` | Critical | 线程/Frame/Target 索引指向越界段/组/外部表 |
| `OMF_FIXUPP_UNKNOWN_LOC_TYPE` | Warning | LOC 类型无已知目标宽度，跳过几何判定 |
| `OMF_FIXUPP_PATCH_OUT_OF_DATA` | Critical | `LOC 偏移 + 宽度(1/2/4/6)` 越出前导数据内容边界 |
| `OMF_FIXUPP_PATCH_OVERLAP` | Critical | 同一前导数据记录上多个修补区间重叠覆写 |

## 关键格式约定（实现依据）

- **索引编码**（TIS OMF 1.1 原文解码公式）：首字节 bit7=0 时为 1 字节
  索引（0–127）；bit7=1 时为 2 字节，`index = ((b0 & 0x7F) << 8) | b1`
  （128–32767）。索引 0 表示“不存在”，表引用按 1-based 校验。
- **记录类型位宽规则**：成对记录类型的最低位为 1 时数值字段为 4 字节
  （`SEGDEF32/PUBDEF32/FIXUPP32/LEDATA32/LIDATA32/MODEND32`），否则为
  2 字节；与段的 Use16/Use32 属性（ACBP P 位）相互独立。
- **ACBP**：`A[7:5]` 对齐、`C[4:2]` 组合、`B[1]` 大段/长度扩展位、
  `P[0]` 描述符 D/B（Use32）位。
- **LIDATA 递归块**：`DataBlock = RepeatCount(u16/u32) + BlockCount(u16) +
  Content`；`BlockCount=0` 时 Content 为 `patternLen:u8 + pattern`；
  非零时 Content 为恰好 BlockCount 个递归 DataBlock。节点展开量 =
  `RepeatCount × (叶子模式长 | 子块展开量之和)`，全程 checked u64。
- **FIXUPP LOCAT**（特殊位打包）：首字节 `[1][M][LOC:4][OffHi:2]`，
  次字节 `OffLo:8`，得到 10 位数据偏移；宽度映射
  `LOC 0/4→1`、`1/2/5→2`、`3/9/13→4`、`11→6`。
- **FIXDAT**：`[T][F][P][TargetField:2][FrameField:3]`；T/F=1 时对应
  2 位线程槽号（目标槽取 bits4–3，帧槽取 bits2–0）；T/F=0 时
  `(P<<2)|TargetField` 为 Target 方法（0/1/2=段/组/外部索引且带位移，
  4/5/6=同类索引无位移），Frame 方法 0/1/2 携带段/组/外部索引。

## 测试覆盖

`tests/test_omf.cpp` 为零依赖迷你框架，17 个用例覆盖：

- **LIDATA 递归展开炸弹**：128 层链触发深度上限；5 层 ×65535 连乘触发
  64 位溢出；2 层 ×65535（≈4 GiB）触发展开容量阈值；并验证普通/良性
  嵌套 LIDATA 的展开长度正确且不误报。
- **段写入越界**：LEDATA 偏移+长度越过 SEGDEF 声明长度、偏移越界、
  LIDATA 展开越界、段索引缺失。
- **未初始化线程**：目标线程槽与帧线程槽两类引用均被拦截；先定义线程后
  引用则放行；8 个线程槽（4 目标 + 4 帧）全部可定义/引用。
- **重叠修补拦截**：同数据记录上 `[0,2)` 与 `[1,3)` 两个 2 字节修补
  被识别；相邻不重叠放行；修补越界（含 6 字节 LOC=11）与宽度映射。
- 另有帧校验和/长度越界/首尾骨架/残留字节、五张表与 2 字节索引编码、
  完整合法模块零发现黄金路径、JSON 转义、300 轮随机/截断/变异不崩溃。

`ctest` 另含 7 个 `samples/` 端到端夹具测试（干净样本 exit 0 + JSON
  `status:"clean"`；6 个恶意样本 `WILL_FAIL` 断言非零退出）。

## 验证记录

- `cmake -S . -B build && cmake --build build`：零警告通过（`-Wall
  -Wextra -Wpedantic -Wshadow`）。
- `ctest --test-dir build`：9/9 通过；`omf386_tests`：17 用例、1614 项
  断言全部通过。
- 独立 ASan+UBSan 构建下全套测试与全部样本/50 个随机文件无内存或未定义
  行为报告。
- 外部宿主程序仅链接 `libomf386.a` + `include/` 即可完成扫描（已验证）。

## 设计边界与约定

- 检测器面向**静态前置审查**：只解析与判定，不实现真正的链接/重定位写回；
  “重叠”按半开区间 `[start,end)` 相交判定。
- 对厂商冲突编码（如 PharLap “Easy OMF-386” 中 LOC=5 表示 32 位偏移、
  A3 仍用 16 位 RepeatCount）按 IBM/Microsoft/TIS 主流规范处理；未知
  LOC 类型发 Warning 并跳过该修补的几何判定，不影响其余规则。
- 安全阈值（深度 64、展开 64 MiB）为默认策略，可经 `ScanOptions` 或 CLI
  参数按宿主资源调整；64 位溢出检测始终生效，不受阈值影响。
