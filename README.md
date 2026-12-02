企业邮件网关与终端文档沙箱在扫描 Office 旧版二进制文档（`.doc`/`.xls`/`.ppt`）及 `.msi` 安装包时，底层容器均为 Microsoft Compound File Binary（MS-CFB v3/v4）。恶意样本常构造结构畸形的 CFB 文件来绕过内容检测或诱发解析器死循环与越界读：例如在 FAT/DIFAT/MiniFAT 扇区链中构造闭环导致无限遍历、让两个不同的目录流（如宏流与无害占位流）共享同一物理扇区制造“双视图”（检测引擎读到 A 视图而宿主程序执行 B 视图）、或在目录红黑树中植入指向自身或不可达节点的游离流以藏匿恶意载荷。请为该 C++17 安全检测网关实现一套可嵌入的纯标准库 MS-CFB 结构完整性与对抗异常检测库，零外部依赖。

必须实现的结构解析与攻击检测规则：
1. **CFB Header（512 字节）强约束校验**：校验魔数 `D0 CF 11 E0 A1 B1 1A E1`、字节序标记 `0xFFFE`、版本与扇区位移匹配关系（v3：`MajorVersion=3` 且 `SectorShift=9` 即 512 字节扇区；v4：`MajorVersion=4` 且 `SectorShift=12` 即 4096 字节扇区，禁止混配）、`MiniSectorShift=6`（64 字节）、`MiniStreamCutoffSize=4096`；校验 `Number of Directory Sectors` 在 v3 中必须为 0；校验总扇区数不超过输入缓冲边界，禁止整数溢出。
2. **DIFAT / FAT / MiniFAT 链环路与跨链重叠检测**：完整解析头内 109 个 DIFAT 条目及后续 DIFAT 扇区链，检测 DIFAT 链环路、越界扇区号及指向自身或特殊保留值（`MAXREGSECT=0xFFFFFFFA` 以上）的非法引用；构建全局物理扇区归属位图，确保每一个物理扇区只能被唯一归属（DIFAT、FAT、Directory、MiniFAT、MiniStream 或某个普通 Stream 之一），若发现两个不同流或结构区共享同一物理扇区（扇区重叠/双视图）或 FAT 链出现环路、链总字节数小于目录声明的 `StreamSize`，必须精确报告冲突扇区号与涉及流名称。
3. **目录项与红黑树（Sibling Tree）双视图及隐藏流检测**：解析每个 128 字节目录项（UTF-16LE 名称长度限制 `<= 64` 字节且以 NUL 结尾，拒绝非法字符 `/`、`\`、`:`、`!`），验证条目 0 必须为 `Root Storage` 且类型合法；从 `Root Storage` 的 `ChildID` 起递归遍历所有子存储的红黑兄弟树（`LeftSiblingID` / `RightSiblingID`），检测树指针越界、节点环路、同级重名冲突（忽略大小写）以及“游离流”（在目录扇区数组中标记为有效 `Stream`/`Storage` 但从根红黑树不可达的隐藏条目，常用于隐藏恶意宏或双解析绕过）。
4. **MiniStream 与常规流分流边界校验**：低于 `4096` 字节的非根流必须走 MiniFAT 且不得越过 `Root Storage` 声明的 MiniStream 边界；高于等于 `4096` 字节的流必须走主 FAT；同时校验 v3 文件中目录项 `StreamSize` 高 32 位异常处理，防止 64 位截断绕过。

库需导出 `CfbInspector`、`CfbFinding`（含缺陷枚举、扇区号、目录项索引与流路径）与 `CfbReport`，配套 CMake 构建配置及自包含单元测试，用代码动态构造合法 v3/v4 CFB 镜像以及 FAT 闭环、DIFAT 越界、双流共享物理扇区、MiniFAT 越界、目录红黑树循环指针、隐藏游离流和 v3/v4 `SectorShift` 混配等完整对抗样本验证。
