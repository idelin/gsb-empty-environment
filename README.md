云骨干网安全遥测汇聚网关通过 IPFIX（RFC 7011）接收来自数千台边缘探针的流记录。由于 IPFIX 允许数据面动态下发 Template Set 定义后续 Data Set 的二进制布局，若收集器未按传输会话与 Observation Domain ID 严格隔离模板表、或对变长信息元素（Variable-Length IE）和模板撤销复用缺乏校验，单台被攻陷的探针即可向其他观测域投毒覆盖模板、伪造 `0xFF` 变长字段越界读取邻近记录，或借由模板撤销后瞬时重定义混淆流审计证据。请为遥测汇聚网关接收引擎编写一个可导入的 Go IPFIX 安全核验包，零外部依赖，仅使用 Go 标准库。

报文解析器严格校验 16 字节 IPFIX 消息头（Version 须为 `0x000A`、Message Length 严格等于报文字节数且 >= 16、Export Time、Sequence Number、Observation Domain ID），随后遍历 Set 链（Set ID=2 为 Template Set、Set ID=3 为 Options Template Set、Set ID >= 256 为 Data Set，拒绝保留 Set ID 0/1 及 4–255；Set Length >= 4 且不得越出 Message Length）。解析 Template / Options Template 记录时，核验 Template ID >= 256、Field Count、Enterprise 位（0x8000）开启时必带 4 字节 Enterprise Number、以及 Options Template 的 Scope Field Count 必须大于 0 且不超过 Field Count；声明长度为 `0xFFFF` 的字段标记为变长 IE。

模板隔离与生命周期安全机制须按 `(传输会话/授权探针身份, Observation Domain ID)` 建立独立模板空间：1）拒绝未授权探针跨 Observation Domain ID 注入或撤销模板；2）收到 `Field Count == 0` 的 Template Withdrawal（RFC 7011 §8.1）后，立即失效旧模板并强制进入冷却期（或要求 Export Time/生命周期推进），禁止在同一报文或冷却期内以不同字段布局立即复用同一 Template ID 实施模板投毒；3）禁止对已生效且未撤销的 Template ID 静默下发字段定义不一致的覆盖模板。

数据记录解码与防越界模块按生效模板逐条解码 Data Set：对变长 IE 严格遵循 RFC 7011 §7——首字节 `< 255` 时为 1 字节长度，首字节 `== 0xFF` 时紧跟 2 字节大端无符号长度，任何长度溢出 Set 剩余边界均须拒绝；严格核对 Set 末尾填充字节必须全为 `0x00` 且填充长度严格小于单条最小记录长度（防止在填充区走私伪造记录）；按照 RFC 7011 §3.1 独立跟踪每个 `(会话, Observation Domain ID)` 的 Data Record 序列号连续性（仅统计 Data Record 条数，不计入 Template/Options Template Set），精确处理 32 位无符号回绕并告警或拦截异常跳变与重放。

导出探针注册、模板库查询与消息核验 Go API，附带离线 `go test` 测试套件，覆盖正常模板/数据解码、跨观测域模板投毒阻断、撤销后冷却期违规复用拦截、变长 IE `0xFF` 越界与非零/超长填充走私检测，以及跨 `0xFFFFFFFF` 数据记录序列号核对。
