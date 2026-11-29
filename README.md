为自治系统边界路由安全防护引擎实现可导入的 Go BGP-4 UPDATE 报文解析与路由源安全校验包（仅使用 Go 标准库、零第三方依赖，可嵌入边界路由器策略引擎调用）：
1. 按 RFC 4271 第 4.3 节与 RFC 7606 解析 BGP-4 UPDATE 二进制报文（16 字节全 0xFF Marker、19–4096 字节 Length、Type=2、Withdrawn Routes、Total Path Attribute Length、Path Attributes 与 IPv4/IPv6 NLRI），严格校验属性标志位（Optional/Transitive/Partial/Extended Length）与载荷长度守恒，拦截属性越界、重复单值属性、非法前缀掩码长度及畸形属性走私。
2. 按 RFC 6793 解析 4 字节 ASN 的 AS_PATH 与 AS4_PATH 段（AS_SEQUENCE 与 AS_SET），执行本地 ASN 环路检测、禁用或拦截异常 AS_SET 伪造拼接，并按规范提取最终 Origin AS。
3. 按 RFC 6811 实现基于前缀树的 RPKI ROA 路由源校验引擎，根据前缀覆盖关系、maxLength 上限与 Origin AS 精确输出 Valid、Invalid 或 NotFound 判定，强制拦截 Origin AS 不匹配或通过更长子前缀绕过 maxLength 的路由劫持宣告，同时支持 ROA 表热更新时的并发安全读取。
提供完整的 go test -race 单元测试，覆盖合法 UPDATE 与 4 字节 ASN 解析、属性长度越界与重复属性拦截、AS_PATH 环路阻断、ROA 子前缀劫持与 Origin 伪造识别及并发读写安全。
