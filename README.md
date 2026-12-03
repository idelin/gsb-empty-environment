浏览器排版引擎加载不可信 OpenType/TrueType（SFNT）Web 字体时，字形光栅化模块极易遭畸形二进制破坏。攻击者会篡改 Offset Table 让 `head`/`loca`/`glyf` 等表物理重叠，在 `glyf` 复合字形（`numberOfContours < 0`）中构造互指递归环耗尽调用栈，或向 `CFF2` CharString 注入连续压栈与超深 `callsubr`/`callgsubr` 调用链打穿操作数栈。请面向该字体准入宿主设计无第三方依赖的 C++17 检测组件，供加载管线直接调用。

核心检测不变量：
1. **SFNT 表目录与校验和审计**：大端序核验 `sfntVersion`（`0x00010000`/`OTTO`/`true`）、`numTables` 与 `searchRange`/`entrySelector`/`rangeShift` 数学一致性，目录按 4 字节 Tag 严格升序无重复；校验各表 `offset` 4 字节对齐、无溢出越界且任意两表物理区间互不重叠；核算各表 32 位累加和及 `head.checksumAdjustment`。
2. **`loca`/`glyf` 复合字形环路检测**：读取 `head.indexToLocFormat`（16/32 位偏移）、`maxp.numGlyphs` 与 `maxComponentDepth`；校验 `loca` 含 `numGlyphs + 1` 个单调非递减偏移且不超 `glyf` 长度；解码所有复合字形 `flags` 与 `glyphIndex`（`< numGlyphs`），在字形引用图上运行三色 DFS 阻断自环、互指环与超深组件炸弹。
3. **`CFF2` INDEX 与 CharString 抽象栈审计**：解析 `CFF2` 头、Top DICT 与 Global/Local Subr INDEX（32 位 `count`、`offSize` 1..4，偏移首项为 1 且递增不越界）；对每个 CharString 静态模拟栈深，解码 1..5 字节整数、`12 xx` 扩展算子与 `blend`/`callsubr`/`callgsubr`，阻断压栈超限、弹栈下溢、子程序越界及调用成环。

通过 `SfntGuardConfig`、`SfntIssue`、`analyze_sfnt` 暴露库接口，配套 CMake 工程与独立测试集，验证合法 TrueType/CFF2 字体以及表重叠、校验和失配、`loca` 非单调、复合字形环路与 CFF2 栈溢出样本。
