终端外设准入网关在允许挂载外部存储设备或磁盘镜像前，需要对原始 exFAT 分区镜像执行无挂载静态漏洞检测，以防内核文件系统驱动因畸形卷结构触发死循环、缓冲区溢出或越界写入。为 C++17 介质安全引擎编写可嵌入的 exFAT 静态检测库，仅用标准库，通过只读字节视图或块读取接口分析镜像并返回结构化告警集合。

镜像结构规范：解析 512 字节主引导扇区（Main Boot Sector，签名 `EXFAT   `、偏移 `0x1FE` 为 `0x55AA`）及配套引导校验和扇区（Boot Checksum Sector，位于第 11 扇区，覆盖前 11 个扇区并跳过 `VolumeFlags` 与 `PercentInUse` 字段）。关键参数包括 `BytesPerSectorShift`（9–12）、`SectorsPerClusterShift`（两者之和不超过 25）、`FatOffset`/`FatLength`、`ClusterHeapOffset`/`ClusterCount` 与 `FirstClusterOfRootDirectory`。解析目录项集（Directory Entry Set）：以 `0x85` File 目录项开头，紧随 `0xC0` Stream Extension 与若干 `0xC1` File Name 项，按规范计算 16 位 EntrySetChecksum 并核对 `SecondaryCount` 与 `NameLength`。

攻击模型与漏洞检测不变量：攻击者常在 U 盘或磁盘镜像中植入畸形元数据以攻击挂载驱动：（1）位移参数越界（如 `BytesPerSectorShift < 9` 或总簇大小超 32MB）及 `FatOffset + FatLength` 与 `ClusterHeapOffset` 区间重叠；（2）引导区校验和与主备引导区不一致；（3）FAT 表中某文件或目录的簇链存在环路、指向非法簇号（`< 2` 或 `>= ClusterCount + 2`）、跨文件共享同一物理簇（交叉链接），或声明为 `NoFatChain` 连续分配但 `DataLength` 超出 `ClusterHeap` 边界；（4）目录项集 `SecondaryCount` 与实际后续 `0xC0`/`0xC1` 项数不符、`NameLength` 超过 255 或与文件名项总容量冲突、校验和错误，或子目录项反向指向祖先目录构成目录树环路；（5）分配位图（`0x81` Allocation Bitmap）长度不足以覆盖 `ClusterCount` 或与已占用簇状态严重矛盾。

测试要求：自包含单元测试须包含标准合法 exFAT 微镜像（零误报通过）以及针对引导区重叠、簇链环路、跨文件交叉簇、目录项集截断/溢出、子目录环路与位图尺寸越界等恶意样本的精准检出验证。
