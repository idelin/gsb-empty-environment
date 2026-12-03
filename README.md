核心网流采集器接收路由器与虚拟交换机上报的 IPFIX（RFC 7011，版本 `0x000A`）及 NetFlow v9（版本 `0x0009`）报文时，因数据流集依赖前置模板定义，易遭伪造源的模板投毒与解析 DoS：攻击者下发 `field_length == 0` 模板诱发解码死循环、未撤回即用同 `Template ID(>=256)` 覆盖活跃模板错位隐藏字段、借 `0xFFFF` 变长字段在数据流填入 `0xFF` 扩展长度越出 Set 边界，或在 Options Template 令 `scope_field_count` 为 0 或超 `field_count` 越界读。请构建无外部依赖的 C++17 解析检测库，供采集宿主嵌入调用。

核心检测规范：
1. **消息头、Set 边界与填充校验**：大端序解码 IPFIX 16 字节头（`Version=10`、`Length` 精确匹配缓冲、`Observation Domain ID`、`Sequence Number`）及 v9 20 字节头（`Version=9`、`Count`、`Source ID`）；遍历 Set（`Length >= 4` 不越尾），校验 Set ID（IPFIX `2/3`、v9 `0/1`、数据 `>= 256`，拦截保留 `4..255`），确认尾部填充短于最小记录宽且全零。
2. **模板投毒与选项作用域审计**：在 `(exporter_id, domain_id)` 隔离域维护模板表；`Field Count == 0` 仅许 IPFIX 撤回已存在模板（拒绝 v9 零字段或撤回未知 ID）；解码 Field Specifier（含 Enterprise Bit 置 1 时 4 字节企业号），阻断 `field_length == 0`、截断企业号及静默改写活跃模板的 `TemplatePoisoning`；对 Options Template 强制 `1 <= scope_field_count <= field_count`。
3. **Data Set 变长溢出与序列检测**：按活跃模板解码 Data Set；遇 `0xFFFF` 按 RFC 7011 第 7 节解码首字节（`< 255` 直接长度，`== 255` 续读 2 字节大端长度），确认不越 Set 尾且单记录消耗 `> 0`；拦截未知/已撤回模板数据流，追踪序列号识别回退与插包。

暴露 `IpfixGuardPolicy`、`IpfixFinding` 与 `IpfixStreamGuard`，配 CMake 工程与测试套件，验证合法流及零长死循环、作用域越界、`0xFF` 溢出、活跃模板投毒和保留 Set ID 拦截。
