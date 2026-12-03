高性能微服务 RPC 网关直接将接收的 FlatBuffers 二进制缓冲映射为内存指针读取，若缺乏前置校验，攻击者可构造恶意偏移触发越界读或无限递归：例如篡改 Table 头部 32 位有符号 `soffset_t` 令 `table_pos - soffset` 下溢、伪造 `< 4` 或奇数 `vtable_size` 破坏槽位、在嵌套 Table 间构造有向环违背 DAG 约束、篡改 `Vector` 长度触发 `count * elem_size` 乘法溢出，或通过钻石 DAG 共享节点制造指数遍历放大炸弹。请为该零拷贝网关宿主开发无第三方依赖的 C++17 Schema 驱动静态校验库。

核心检测不变量：
1. **Schema 描述与根表引导**：调用方以内存结构体描述 Schema（Table 槽位、标量、定长 Struct、String、Vector 及 Union 配对）；小端序校验 `root_offset`（支持可选 4 字节 File Identifier）4 字节对齐且位于 `[4, buf_len - 4]`，全程使用防溢出 64 位算术。
2. **`vtable` 与字段对齐强校验**：对每个 Table 安全计算 `vtable_pos = table_pos - soffset`（防负值反转下溢），校验 `vtable_pos` 2 字节对齐且 `vtable_pos + 4 <= buf_len`；读取 `vtable_size` 与 `table_inline_size`（均 `>= 4`、`vtable_size` 偶数且不越界）；逐槽确认非零偏移满足 `4 <= field_off`、`field_off + field_size <= table_inline_size` 及自然对齐。
3. **DAG 环路、Vector 溢出与放大防御**：递归遍历时用活动栈集合阻断任何回指祖先的 `CyclicReference`，并统计总节点访问与验证字节预算拦截钻石 DAG 指数放大；对 String 校验长度不越界且末尾 `\0` 终止；对 Vector 校验 `count * elem_size` 无溢出不越尾；对 Union 校验 `type` 与值字段同步存在合法。

导出 `FbSchema`、`FbVerifyPolicy`、`FbFinding` 与 `verify_flatbuffer`，配套 CMake 工程与测试套件，验证合法嵌套缓冲及 `vtable` 下溢、奇 `vtable_size`、Table 互指环、钻石炸弹、Vector `0x40000001` 溢出、缺 `\0` 字符串和 Union 错配对抗样本。
