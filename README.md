macOS 终端软件分发审核系统挂载外部 `.dmg`（UDIF）镜像前，须防范针对 `DiskImages` 解析层的畸形元数据利用。UDIF 末尾为 512 字节 `koly` 尾块，指向内嵌 XML plist，内含 `blkx` 数组与 Base64 编码的 `mish` 块表。攻击者可篡改 `koly` 令 `DataFork` 与 `Xml` 区域重叠、在 40 字节 `BlockRun` 条目中构造重叠逻辑扇区制造扫描与挂载双视图，或伪造极小 `CompressedLength` 映射海量逻辑扇区的压缩炸弹。请实现无外部依赖的 C++17 检测库，供该 macOS 镜像宿主调用。

核心检测规则：
1. **`koly` 尾块与全局布局**：大端序解析文件末尾 512 字节 `koly`（魔数 `0x6B6F6C79`、`Version == 4`、`HeaderSize == 512`、`DataFork`/`RsrcFork`/`Xml` 偏移与长度、`SectorCount`）；确保四块物理区均在文件内、无 64 位溢出且两两互不重叠，拒绝超大 `XmlLength`。
2. **严格 XML Plist 与 Base64 `mish` 解码**：内置严格 XML plist 解析模块，拒绝 `<!DOCTYPE>`/`<!ENTITY>` XXE 声明与超深嵌套；提取 `resource-fork` -> `blkx` 的 `<data>` 并严格 Base64 解码；核验 204 字节大端 `mish` 头（魔数 `0x6D697368`、`Version == 1`、`BlocksRunCount`）与后续 `BlocksRunCount * 40` 运行表长度一致。
3. **Block Run 双视图与膨胀炸弹审计**：解码 40 字节 `BlockRun`，仅放行规范 `EntryType`（零填/RAW/忽略/ADC/ZLIB/BZ2/LZFSE/LZMA/注释/终结符 `0xFFFFFFFF`）且终结符居尾；校验全部有效逻辑扇区不超 `koly.SectorCount` 且严格无重叠，物理压缩区落于 `DataFork` 内且无重叠；核算单块与整盘展开字节对压缩字节膨胀比拦截炸弹。

公开 `UdifAuditPolicy`、`UdifFinding`、`inspect_udif_image` 接口，配套 CMake 工程与测试套件，验证合法 UDIF 镜像以及 XXE、`koly` 重叠、`mish` 扇区双视图、物理越界和压缩炸弹用例。
