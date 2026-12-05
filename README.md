OTA 固件分发与刷机包准入平台在接收厂商或第三方提交的 Android Sparse Image（`simg`）分区镜像时，需在还原为原始磁盘镜像前先执行静态漏洞检测，防止恶意镜像触发存储空间耗尽、64 位块偏移溢出或尾部畸形数据注入。请为 Go 固件安全网关实现可导入的 `simg` 静态检测组件，仅依赖 Go 标准库，直接分析 `io.ReaderAt` 或字节切片并输出结构化检测结论。

二进制容器规范：小端 28 字节 `sparse_header` 以魔数 `0xED26FF3A` 开头，包含 `major_version`（1）、`minor_version`（0）、`file_hdr_sz`（>= 28）、`chunk_hdr_sz`（>= 12）、`blk_sz`（须为 >= 4096 且为 4096 整数倍）、`total_blks`、`total_chunks` 与 `image_checksum`。其后依次排列 `total_chunks` 个 12 字节 `chunk_header`（`chunk_type`、`reserved1`、`chunk_sz` 以块为单位、`total_sz` 以字节为单位）：`0xCAC1`（RAW，载荷长度须等于 `chunk_sz * blk_sz`）、`0xCAC2`（FILL，载荷固定 4 字节填充值）、`0xCAC3`（DONT_CARE，载荷为 0 字节）与 `0xCAC4`（CRC32，载荷固定 4 字节校验和且 `chunk_sz` 必须为 0）。

攻击模型与漏洞检测不变量：攻击者可构造恶意 `simg` 文件实施拒绝服务与内存越界攻击：（1）`blk_sz * total_blks` 或单个 `chunk_sz * blk_sz` 发生 64 位乘法溢出，或 `file_hdr_sz`/`chunk_hdr_sz` 异常缩小导致头解析越界；（2）利用极小体积的 `FILL` 或 `DONT_CARE` Chunk 声明极大逻辑块数，使还原后逻辑镜像尺寸与输入文件体积之比或总逻辑容量突破安全阈值（稀疏膨胀炸弹）；（3）单个 Chunk 的 `total_sz` 小于 `chunk_hdr_sz`、与 `chunk_type` 要求的载荷字节数不符，或累计字节偏移超出输入镜像末尾（截断越界）；（4）所有非 CRC32 Chunk 累加的 `chunk_sz` 总和与头部 `total_blks` 不一致，或文件末尾夹带未声明的多余尾随数据，或存在未知 `chunk_type` 与非零保留字段；（5）当携带 `CRC32` Chunk 时，流式还原语义计算的校验值与声明值不符。

测试与验证要求：编写自包含单元测试，验证包含 RAW、FILL、DONT_CARE 与 CRC32 四类 Chunk 的合法镜像零误报通过，同时覆盖 64 位乘法溢出、膨胀炸弹拦截、载荷长度不匹配、累计块数错位、文件截断与未知 Chunk 类型的恶意样本精准检出。
