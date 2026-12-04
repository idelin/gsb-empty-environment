文档沙箱与办公网关在静态审计内嵌 Windows Enhanced Metafile（MS-EMF）图元文件时，攻击者常借二进制记录流与 GDI 句柄表触发内存破坏：在 `EMR_HEADER` 中伪造越界 `nBytes`/`nRecords` 或将 `nHandles` 置零却引用高索引句柄、构造非 4 字节对齐或小于 8 字节的 `iSize` 导致死循环或越界读、通过对象创建/选择/删除对 `ihObject` 制造越界写或释放后复用（UAF），或在 `EMR_STRETCHDIBITS`/`EMR_BITBLT` 中伪造 DIB 偏移越出记录边界及构造超大 `biWidth * biBitCount` 诱发扫描行步长 32 位乘法溢出。

请为文档威胁分析宿主实现可嵌入的零外部依赖 C++17 静态检测库，离线解析原始 EMF 字节流并输出漏洞告警报告。头与流遍历层按小端序校验首记录为 `EMR_HEADER`（`0x00000001`）、`dSignature == 0x464D4520`、`nVersion == 0x00010000`、`nBytes <= input.size()`、`iSize >= 88` 且 4 字节对齐；遍历后续记录至 `EMR_EOF`（`0x0000000E`），校验每条 `iSize >= 8`、`iSize % 4 == 0`、`offset + iSize <= nBytes` 无溢出、记录总数匹配 `nRecords` 且 `EMR_EOF` 尾部 `nSizeLast == iSize`、无未终止流或截断记录。句柄表审计引擎按 `nHandles` 建立受限槽位表（索引 `0` 保留），跟踪对象创建、`EMR_SELECTOBJECT`（区分 Stock Object 高位 `0x80000000`）与 `EMR_DELETEOBJECT`，精确检出 `ihObject == 0` 或 `ihObject >= nHandles` 越界、覆盖未释放槽位及释放后继续选中。DIB 与多边形检查层审计 `EMR_STRETCHDIBITS`/`EMR_SETDIBITSTODEVICE`/`EMR_POLYPOLYGON`：校验 `offBmiSrc`/`cbBmiSrc`/`offBitsSrc`/`cbBitsSrc` 落在记录内、计算 4 字节对齐步长 `stride * abs(biHeight)` 无 32 位溢出且不超 `cbBitsSrc`，并验证多边形顶点数乘单点字节数无溢出。交付纯 C++17 头文件、源码、CMake 配置与单元测试，覆盖合法 EMF 流、记录尺寸非对齐越界、句柄越界与释放后复用、DIB 步长溢出及缺失 `EMR_EOF` 检出。

---

## 交付实现：`emf_audit`

上述需求已实现为零外部依赖的 C++17 静态检测库，详见 [`docs/EMF_AUDIT.md`](docs/EMF_AUDIT.md)。

- 公共头文件：`include/emf_audit/emf_audit.hpp`（`emf_audit::audit_emf` / `audit_emf_file` / `Report`）
- 实现源码：`src/emf_audit.cpp`（有界小端读取、记录遍历、句柄表、DIB/多边形审计、文本与 JSON 报告）
- 命令行：`tools/emf_audit_cli.cpp`（`emf_audit_cli <file.emf> [--json]`）
- 单元测试：`tests/test_emf_audit.cpp` + `tests/emf_builder.hpp`（26 个测试套件、103 项断言，CTest 注册）

构建与测试：

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

测试覆盖：合法完整 EMF 零告警；头字段/尺寸/对齐/越界与缺失 `EMR_EOF`；句柄索引越界、`nHandles=0`、槽位覆盖、释放后复用（UAF）、双重删除与 Stock Object 区分；DIB `biWidth*biBitCount` 与 `stride*|biHeight|` 的 32 位溢出、DIB 偏移越界与 `cbBitsSrc` 不足；多边形顶点乘法溢出/截断/计数不一致；以及垃圾输入不崩溃。
