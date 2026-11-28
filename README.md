Android 应用安全静态检测引擎在反编译或加载 `.dex` 字节码前，需要对原始 DEX 文件（035–041 版本）的头部完整性、`map_list` 节区布局、索引表及 ULEB128/SLEB128 编码载荷执行底层结构审计，防止恶意加固或攻击样本利用头部校验和伪造、`map_list` 与主表区间重叠、恶意截断/超长 LEB128 编码或 `code_item` 寄存器越界导致解析器崩溃或躲避静态查杀。请在当前仓库中实现一个可嵌入的 C++17 静态库（仅提供头文件与库接口，零第三方依赖，自行实现 Adler-32 与 SHA-1，`-std=c++17 -Wall -Wextra -Wconversion -Werror` 零告警编译）：

1. **112 字节 DEX Header 与双重完整性校验**：校验 8 字节魔数（`dex
035\0` 至 `dex
041\0`）、`endian_tag == 0x12345678`、`header_size == 0x70`、`file_size` 严格等于输入缓冲长度（拒绝尾部附加隐藏载荷）、`data_off` 与 `data_size` 边界；按规范重算 `Adler-32(bytes[12..file_size))` 与 `SHA-1(bytes[32..file_size))` 并分别比对 `checksum` 和 `signature` 字段，精确报告任何篡改。
2. **主索引表边界与 `map_list` 一致性/防重叠审计**：校验 `string_ids`、`type_ids`、`proto_ids`、`field_ids`、`method_ids`、`class_defs` 各表的 4 字节对齐、条目数乘以定长无溢出且互不重叠、全部落于 `file_size` 内；解析 `map_off` 指向的 `map_list`，校验各 `map_item` 类型无重复、核心索引表的 `(size, offset)` 与 DEX Header 声明完全一致（拦截修改 `map_list` 欺骗解析器的双面 DEX 攻击），并验证各数据节区（`string_data`、`type_list`、`class_data`、`code_item` 等）均落于 `[data_off, data_off + data_size)` 内且无非法区间重叠。
3. **严格 LEB128 解码与 `string_data`/`class_data`/`code_item` 越界核验**：实现严格 5 字节上限的 ULEB128/SLEB128 解码器（拒绝超过 5 字节、第 5 字节高位溢出或触及文件尾未终止的畸形编码）；遍历 `string_ids` 验证 MUTF-8 长度与 `\0` 终止符；遍历 `class_defs` 关联的 `class_data_item`（增量字段/方法索引校验单调不越界）及其指向的 `code_item`，校验 `ins_size <= registers_size`、`outs_size <= registers_size`、指令流 `insns_size * 2` 不越界、以及 `tries` / `handlers` 异常表覆盖范围不超过 `insns_size`。

交付头文件、源码、构建配置与单元测试，覆盖合法 DEX 035/039 构造与全量验证、Adler-32/SHA-1 失配、`map_list` 与 Header 不一致欺骗、主索引表区间重叠、超长 6 字节 ULEB128 攻击及 `code_item` `ins_size > registers_size` 与指令流越界等攻防场景。
