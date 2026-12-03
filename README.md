自建代码托管平台在接收客户端推送的 Git Packfile v2（`.pack` 与 `.idx` v2）时，易遭解包器 DoS 与越界攻击：恶意客户端在 `OBJ_OFS_DELTA`（类型 6）中篡改负偏移使其为 0、越出 12 字节包头、指向非对象边界或成环；串联超深 `OBJ_REF_DELTA`（类型 7）形成深度炸弹；在 Delta 指令流伪造源/目标长度、构造越界 `COPY` 或借助 Zlib 触发内存膨胀；亦可投喂扇出非单调或 CRC32 篡改的 `.idx`。请用纯 C++17 实现无外部依赖的核验库（内置 RFC 1950/1951 Inflate 与 SHA-1/CRC32），供托管宿主调用。

核心检测规范：
1. **`.pack` v2 边界与对象偏移**：大端序校验 12 字节头（`PACK`、版本 `2`、`object_count`）与尾部 20 字节 SHA-1；解码变长类型与解压尺寸（仅许类型 `1..4`/`6`/`7`，防移位溢出），记录全部对象起始偏移并确认总数吻合且紧邻尾部校验和。
2. **有界 Inflate 与膨胀拦截**：内置带硬上限的纯 C++17 Inflate（支持未压缩、固定/动态霍夫曼块与 Adler-32），流式统计输出字节，超出声明尺寸或策略上限即中止报 `DecompressionBomb`/`SizeMismatch`。
3. **Delta 依赖图与指令审计**：按 Git 规范解码 `OFS_DELTA` 负偏移（续传字节加 1 左移 7 位），强制 `neg_offset > 0`、`cur_offset - neg_offset >= 12` 且命中对象起始表；关联 `REF_DELTA` 基 OID，阻断依赖环与超限链深；校验 Delta 载荷 `src_size` 匹配基对象、`COPY` 不越 `src_size`、`INSERT` 不越界且总输出等于 `dst_size`。
4. **`.idx` v2 一致性**：解析可选 `.idx` v2（`0xFF744F63`、256 项单调 Fanout、有序 OID、CRC32、32/64 位偏移与双 SHA-1）并与 `.pack` 逐项核对。

提供 `PackAuditPolicy`、`PackFinding`、`inspect_packfile` 接口、CMake 配置与单元测试，覆盖合法包及负偏移非法、深度炸弹、`COPY` 越界、Zlib 炸弹与 `.idx` 篡改用例。
