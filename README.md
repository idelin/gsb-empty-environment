企业邮件附件沙箱与终端准入网关在扫描 Windows 编译帮助文件（`.chm`，底层采用 Microsoft Info-Tech Storage Format 即 ITSF v3）时，攻击者常通过构造畸形 ITSF/ITSP 头部、目录 B-Tree 与内容节映射来绕过静态 HTML/脚本提取或击穿解包器：例如在 `PMGL`（Directory Listing）叶子块中伪造循环 `next_chunk` 链表或让 `PMGI` 索引块指向非法的块号诱发死循环、令两个不同文件路径（如无害帮助页与隐蔽恶意脚本流）在 `Content Section 0`（未压缩节）或 `Section 1`（MSCompressed 节）指向互相重叠的字节区间制造双视图、篡改 `LZXC` ControlData 与 `ResetTable` 块偏移触发解压内存溢位，或在 UTF-8 路径中植入 `../` 与非规范 `ENCINT` 变长整数混淆解析。请为该 Go 安全网关实现一个可导入的零外部依赖 Go 包，对原始 CHM/ITSF 二进制流执行端到端结构与对抗异常静态检测。

必须实现的核心解析与安全不变量：
1. **ITSF 主头（96 字节）与 Header Section Table 强校验**：校验魔数 `ITSF`（`0x49545346`）、版本 `version == 3`、`header_length == 96`、`dir_offset` 与 `header_section_0`/`header_section_1` 偏移及长度互不重叠且不越出文件总长；核对 `Header Section 0`（24 字节）中 `file_size` 与实际输入字节数一致；核对 `Header Section 1` 即 `ITSP` 目录头（84 字节）：魔数 `ITSP`、版本 `1`、`header_length == 84`、`chunk_size`（常见 `4096`，须为正且不越界）、`density`、`depth`（`1` 表示无索引块、`>= 2` 需存在有效根 `PMGI`）、`root_index_chunk`、`first_pmgl_chunk`、`last_pmgl_chunk` 与 `num_chunks` 全部在合法区间内且 `HeaderSection1.offset + 84 + num_chunks * chunk_size <= content_offset`。
2. **`ENCINT` 变长整数与 `PMGL`/`PMGI` 目录 B-Tree 完整度校验**：严格实现 CHM 特有的大端 7 位变长整数 `ENCINT` 解码（拒绝前导 `0x80` 非规范编码、拒绝超过 64 位溢出与截断）；从 `first_pmgl_chunk` 沿 `next_chunk` 链遍历全部 `PMGL` 叶子块（同时校验 `prev_chunk` 双向一致、追踪已访问块号阻断环路、校验尾部 QuickRef 偏移表不越界与 `free_space` 合法）；当 `depth >= 2` 时从 `root_index_chunk` 校验 `PMGI` 索引块的键按大小写不敏感字典序严格递增、无环路且所指叶子块全部可达，检测脱离 `PMGL` 链的孤立隐藏目录块。
3. **内容节（Section 0/1）区间重叠与 `LZXC`/`ResetTable` 边界审计**：解析每个目录项的 `(name, content_section, offset, length)`；对 `Section 0`（未压缩节，位于 `content_offset` 之后），构建全局物理字节区间表，检测任意两个文件（非零长度）发生区间重叠（双视图篡改）或 `content_offset + offset + length > file_size`；识别 `::DataSpace/Storage/MSCompressed/ControlData`（`LZXC` 魔数、`reset_interval`、`window_size` 须为 2 的幂且非零）与 `Transform/{7FC28940-9D31-11D0-9B27-00A0C91E9C7C}/InstanceData/ResetTable`（校验表版本 `2`、`entry_size == 8`、`table_offset`、`uncompressed_len`、`compressed_len`、`block_len` 与每个 64 位重置偏移严格单调递增且不越出 `Content` 压缩流边界，同时对 `Section 1` 解压逻辑区间检测跨文件重叠及膨胀比超限）。
4. **路径规范化、重名冲突与高危载荷标记**：校验所有非 `::DataSpace/` 系统流的普通文件路径必须以 `/` 开头、合法 UTF-8、不含 `\0`、`\`、`.`、`..` 穿越段，检测大小写折叠后的同路径覆盖冲突；对包含 `Section 0/1` 中隐藏非目录引用孤立字节区或异常 `::DataSpace` 元数据篡改输出结构化告警。

导出 `InspectChm`、`ChmPolicy`、`ChmFinding` 与 `ChmReport`，配套零外部依赖 `go test` 测试套件，通过代码合成合法 ITSF v3 CHM 镜像（含 `ITSP`、`PMGL`/`PMGI`、`Section 0` 文件及合法 `LZXC`/`ResetTable` 元数据）以及 `ENCINT` 前导 `0x80` 非规范编码、`PMGL` `next_chunk` 闭环、`Section 0` 双文件偏移重叠（双视图）、`ResetTable` 偏移非单调/越界、`ITSF` 头部与 `ITSP` 区间重叠、孤立隐藏 `PMGL` 块和含 `../` 路径穿越等对抗用例。

---

## 交付实现：`chm` 零依赖静态检测包

本仓库根目录即为 Go 包 `chm`（模块 `formal.local/w03-1607a116db`，仅使用标准库），对原始 CHM/ITSF v3 字节流执行端到端结构与对抗异常静态检测，不解压 LZX、不执行任何 CHM 内容。

### 用法

```go
import chm "formal.local/w03-1607a116db"

report, err := chm.InspectChm(rawCHMBytes, chm.DefaultPolicy())
if err != nil { /* 仅用于策略/程序错误；畸形 CHM 一律体现为 report.Findings */ }

if report.Blocked { // 存在 High/Critical 发现，网关应隔离/拦截
    for _, f := range report.Findings {
        log.Printf("[%s] %s @%d chunk=%d path=%q: %s", f.Code, f.Severity, f.Offset, f.Chunk, f.Path, f.Message)
    }
}
// report.Files / report.Header.ITSP / report.Directory / report.Lzxc / report.ResetTable
// 提供完整解析视图；report.HasCode(chm.CodeContentRangeOverlap) 可按码检索。
```

`ChmPolicy` 零值即可用（自动套用默认值），可调项包括 `MaxInputBytes`、`MaxInflationRatio`（默认 256）、`MinHiddenGapBytes`（默认 16）、`MaxPathBytes`（默认 4096）、`ScanHiddenSlack` 与 `StrictPaths` 开关。

### 实现文件

- `chm.go`：公开 API（`InspectChm`/`ChmPolicy`/`ChmFinding`/`ChmReport`、严重级与全部 finding code）与扫描编排。
- `encint.go`：CHM 大端 7 位 `ENCINT` 严格解码（拒绝前导 `0x80` 非规范编码、64 位溢出、截断）与规范编码器。
- `wire.go`：ITSF/HS0/ITSP/PMGL/PMGI/LZXC/ResetTable 偏移常量与小端读取、区间工具。
- `headers.go`：96 字节 ITSF 主头、Header Section Table 重叠/越界、HS0 `file_size`、84 字节 ITSP 与 chunk 地址不变量。
- `directory.go`：PMGL/PMGI 解析、`next/prev` 双向链与环路阻断、QuickRef 尾部偏移表校验、PMGI 大小写不敏感键序/图环/目标可达、槽位与目录间隙孤立块扫描。
- `sections.go`：Section 0 物理区间与 Section 1 逻辑区间重叠扫描、越界与孤立字节间隙、LZXC 参数（2 的幂）与 ResetTable 版本/`entry_size`/表边界/单调偏移/Content 边界/膨胀比审计。
- `paths.go`：路径 UTF-8/NUL/反斜杠/绝对前缀/`.`/`..` 段校验、大小写折叠冲突与高危扩展名标记。

### 测试与对抗用例映射

运行：`go test -count=1 ./...`（无需网络、无外部依赖）。合成器位于 `fixture_test.go`，通过代码构造合法镜像与全部对抗样本：

- `TestValidSyntheticCHMIsClean`：合法 ITSF v3（ITSP + PMGI 根 + 双 PMGL 链 + Section 0 文件 + 合法 LZXC/ResetTable），断言零 finding。
- `TestENCINTNonCanonicalLeading80` / `TestEncint*`：前导 `0x80`、截断、>64 位溢出与往返。
- `TestPMGLNextChunkCycle` / `TestPMGLPrevLinkMismatch`：`next_chunk` 自环与 `prev_chunk` 双向不一致。
- `TestSection0OverlapDoubleView` / `TestSection1LogicalOverlap`：双文件区间重叠双视图（两节均覆盖）。
- `TestResetTableNonMonotonic` / `TestResetTableOffsetOutOfBounds` / `TestResetTableHeaderFields` / `TestInflationRatioExceeded` / `TestLzxParamsInvalid`。
- `TestItsfItspRegionOverlap` / `TestHS0FileSizeMismatch` / `TestITSPDirectoryAreaOverflow`：头部区间重叠、file_size 不符、目录区越界。
- `TestOrphanHiddenPMGLInSlack` / `TestDetachedPMGLSlot` / `TestPMGIKeyOrderViolation` / `TestPMGITargetOutOfRange` / `TestQuickRefOffsetOutOfBounds`。
- `TestPathTraversalSegment` / `TestCaseFoldPathConflict` / `TestValidatePathNameRules` / `TestRiskyExtensionMarking`。
- `TestInspectEmptyAndGarbage` 与 `chm_api_test.go`（外部包 `package chm_test`）：畸形输入结构化报告与公开 API 导入冒烟。
