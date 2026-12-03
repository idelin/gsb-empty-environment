Hyper-V 兼容虚拟化后端经由 VMBus 共享环形缓冲与 GPADL 接收客户机 I/O 消息时，面临严峻的共享内存并发篡改风险。因 4KB 控制页（`write_index`/`read_index`）与数据环可被客户机随时改写，攻击者可在宿主机两次读包头间制造 TOCTOU 双读篡改（先以合法 `len8`/`offset8` 过检再瞬间改大触发越界拷贝）；伪造未 8 字节对齐或超容量指针；在回卷包尾篡改 8 字节反向索引；或在 GPADL 中提交 `byte_offset >= 4096`、`byte_count == 0`、越界 PFN 或跨段物理页重叠实施越界 DMA。需打造无外部依赖的 C++17 快照审计库，嵌入该虚拟化宿主调用。

核心检测不变量：
1. **指针、TOCTOU 双读与回卷包校验**：小端序解析 4KB 控制页，核验数据环容量为 4096 倍数、`write_index`/`read_index` 小于容量且 8 字节对齐；通过调用方快照视图（可模拟双读间异步改写）先将待检包一次性快照至私有缓冲，再核对 16 字节 `vmpacket_descriptor`（`offset8*8 >= 16`、`len8*8 >= offset8*8`、`len8*8 + 8 <= 可用长度`、回卷拼接及尾部反向索引低 32 位等于起始偏移），并与二次探测比对捕获 TOCTOU 篡改。
2. **控制包类型与 `DataUsingGpaDirect` 审计**：仅放行合法包类型（`0x0006`/`0x0009`/`0x000A`/`0x000B`）；对 `DataUsingGpaDirect` 解析 `rangecount` 与 `gpa_range`，无溢出计算页数 `(byte_offset + byte_count + 4095) / 4096`，确认全部 PFN 在 `offset8*8` 与授权物理页内且 `byte_offset < 4096`、`byte_count > 0`。
3. **GPADL 分片建表与页重叠检测**：有状态追踪 `GPADL_HEADER`/`GPADL_BODY`，核验 `range_buflen` 吻合、拒绝重复或未就绪句柄；展开全部 `(pfn, page_offset, length)` 区间，检出不同 Range 物理页重叠或引用宿主保留 PFN。

提供 `VmbusGuardPolicy`、`VmbusFinding`、`VmbusRingGuard` 接口、CMake 构建定义与测试集，验证合法回卷包与 GPADL、未对齐指针、尾索引篡改、模拟 TOCTOU、`gpa_range` 溢出及页重叠攻击。
