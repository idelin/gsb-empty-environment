云原生制品库与供应链准入网关验收上游提交的 SPDX 2.3 JSON 与 CycloneDX 1.5 JSON 软件物料清单（SBOM）时，若仅做常规反序列化，极易被对抗 SBOM 绕过漏洞扫描与合规策略：攻击者在原始 JSON 中塞入同名重复键（Shadow Key）制造前后端双视图、在依赖图中构造闭环或将恶意组件藏于根不可达的孤立节点躲避遍历、用非常规百分号编码或双向控制字符（BiDi）构造畸形 PURL 与通配符滥用的 CPE 2.3 逃避 CVE 匹配，或伪造弱哈希与畸形许可证表达式。为该 Go（1.21+）供应链网关宿主实现可导入、零外部依赖的 SBOM 对抗安全校验包。

核心检测能力：
1. **严格 JSON Token 预检与阴影键拦截**：基于标准库 `encoding/json` 词法 Token 流实现对象级扫描，在结构化解码前检出任意层级重复键名（含大小写归一化撞键），强制限制最大嵌套深度，拒绝尾随脏字节与 `U+202E` 等 Unicode BiDi 混淆控制符。
2. **SPDX 2.3 / CycloneDX 1.5 统一图模型与拓扑攻击检测**：自动识别两类规范，核验 `SPDXID`/`bom-ref` 唯一性及根节点声明一致性；在统一有向依赖图上执行环路检测（精确输出成环路径，区分合法逆向关系与真实依赖环）、拦截指向不存在节点的悬空边，并检出根组件不可达的隐藏孤立组件（Orphan Component）。
3. **PURL/CPE 2.3 混淆防御与哈希/许可证审核**：严格解析 PURL（`pkg:type/namespace/name@version?qualifiers#subpath`），强制 `type` 合法、拒绝将普通未保留字符编码为 `%61` 等混淆逃逸、拦截 `subpath` 含 `..` 穿越与重复 qualifier；严格校验 13 段 CPE 2.3 串，识别未转义冒号、全 `*` 通配欺骗及与同组件 PURL 的 vendor/product 冲突；核验 `checksums`/`hashes` 算法与十六进制长度严格匹配（拒绝全零占位），并递归下降校验 SPDX 许可证表达式（`AND`/`OR`/`WITH` 与括号）及白名单合规性。

导出 `Policy`、`Finding`、`Report` 与 `InspectSBOM`，附带 `go.mod` 与 `testing` 测试集，覆盖合法双规范 SBOM、重复键阴影覆盖、依赖环路、孤立组件、PURL 编码混淆与穿越、全通配 CPE、畸形哈希及 BiDi 字符注入用例。
