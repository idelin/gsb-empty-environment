云原生制品库与供应链准入网关验收上游提交的 SPDX 2.3 JSON 与 CycloneDX 1.5 JSON 软件物料清单（SBOM）时，若仅做常规反序列化，极易被对抗 SBOM 绕过漏洞扫描与合规策略：攻击者在原始 JSON 中塞入同名重复键（Shadow Key）制造前后端双视图、在依赖图中构造闭环或将恶意组件藏于根不可达的孤立节点躲避遍历、用非常规百分号编码或双向控制字符（BiDi）构造畸形 PURL 与通配符滥用的 CPE 2.3 逃避 CVE 匹配，或伪造弱哈希与畸形许可证表达式。为该 Go（1.21+）供应链网关宿主实现可导入、零外部依赖的 SBOM 对抗安全校验包。

核心检测能力：
1. **严格 JSON Token 预检与阴影键拦截**：基于标准库 `encoding/json` 词法 Token 流实现对象级扫描，在结构化解码前检出任意层级重复键名（含大小写归一化撞键），强制限制最大嵌套深度，拒绝尾随脏字节与 `U+202E` 等 Unicode BiDi 混淆控制符。
2. **SPDX 2.3 / CycloneDX 1.5 统一图模型与拓扑攻击检测**：自动识别两类规范，核验 `SPDXID`/`bom-ref` 唯一性及根节点声明一致性；在统一有向依赖图上执行环路检测（精确输出成环路径，区分合法逆向关系与真实依赖环）、拦截指向不存在节点的悬空边，并检出根组件不可达的隐藏孤立组件（Orphan Component）。
3. **PURL/CPE 2.3 混淆防御与哈希/许可证审核**：严格解析 PURL（`pkg:type/namespace/name@version?qualifiers#subpath`），强制 `type` 合法、拒绝将普通未保留字符编码为 `%61` 等混淆逃逸、拦截 `subpath` 含 `..` 穿越与重复 qualifier；严格校验 13 段 CPE 2.3 串，识别未转义冒号、全 `*` 通配欺骗及与同组件 PURL 的 vendor/product 冲突；核验 `checksums`/`hashes` 算法与十六进制长度严格匹配（拒绝全零占位），并递归下降校验 SPDX 许可证表达式（`AND`/`OR`/`WITH` 与括号）及白名单合规性。

导出 `Policy`、`Finding`、`Report` 与 `InspectSBOM`，附带 `go.mod` 与 `testing` 测试集，覆盖合法双规范 SBOM、重复键阴影覆盖、依赖环路、孤立组件、PURL 编码混淆与穿越、全通配 CPE、畸形哈希及 BiDi 字符注入用例。

## 使用方式

包名为 `sbomguard`，仅依赖 Go 标准库。

```go
package main

import (
	"fmt"
	"os"

	sbomguard "formal.local/w04-6bed914c09"
)

func main() {
	data, err := os.ReadFile("bom.json")
	if err != nil {
		panic(err)
	}

	report := sbomguard.InspectSBOM(data, sbomguard.Policy{
		MaxDepth:       48,
		MaxComponents:  5000,
		AllowedLicenses: []string{"MIT", "Apache-2.0", "BSD-3-Clause"},
	})
	if !report.Valid {
		for _, finding := range report.Findings {
			fmt.Printf("%s %s %s: %s\n",
				finding.Severity, finding.Code, finding.Path, finding.Message)
		}
		os.Exit(1)
	}

	fmt.Printf("valid %s SBOM: %d components, %d graph edges\n",
		report.Format, report.Components, report.Edges)
}
```

`InspectSBOM(data)` 使用推荐默认策略；也可显式传入 `Policy`。完整输入在读入后可能很大，网关应在调用前按自身限额限制字节数。解析失败、图攻击和组件级审核问题均写入 `Report.Findings`，不会 panic。

### Policy

- `MaxDepth` / `MaxJSONDepth`：JSON 对象/数组最大嵌套深度，默认 64；`MaxJSONDepth` 非零时优先。
- `MaxComponents`：最大图节点数量，默认 10000。
- `AllowedPURLTypes`：PURL 类型白名单；为空时使用内置的常用类型集合。
- `AllowedLicenses`：SPDX 许可证标识白名单；为空时仅做表达式语法校验。
- `AllowedHashAlgorithms`：哈希算法白名单；为空时使用内置强算法集合。
- `AllowedCPEVendors` / `AllowedCPEProducts`：可选 CPE vendor/product 白名单。
- `AllowWeakHashes`：显式允许 MD5/SHA-1/CRC32/Adler32；默认拒绝。

### Finding 与 Report

`Finding` 包含稳定的 `Code`、`Severity`（`error` 或 `warning`）、JSON Pointer 风格的 `Path`、组件标识 `Component`、`Message` 与 `Evidence`。`Report` 包含 `Valid`、`Format`、`Findings`、`Components`、`Edges` 与 `Roots`。只有 `error` 级 finding 会使 `Valid=false`。

主要错误码：

- JSON：`JSON_DUPLICATE_KEY`、`JSON_DEPTH_EXCEEDED`、`JSON_BIDI_CONTROL`、`JSON_TRAILING_DATA`。
- 图：`GRAPH_DEPENDENCY_CYCLE`、`GRAPH_ORPHAN_COMPONENT`、`GRAPH_DANGLING_EDGE`、`GRAPH_ROOT_DECLARATION_INVALID`、`GRAPH_ROOT_DECLARATION_MISMATCH`。
- PURL/CPE：`PURL_ENCODED_UNRESERVED`、`PURL_SUBPATH_TRAVERSAL`、`PURL_DUPLICATE_QUALIFIER`、`CPE_UNESCAPED_COLON`、`CPE_ALL_WILDCARDS`、`PURL_CPE_CONFLICT`。
- 哈希/许可证：`HASH_WEAK_ALGORITHM`、`HASH_LENGTH_MISMATCH`、`HASH_ALL_ZERO`、`LICENSE_EXPRESSION_INVALID`、`LICENSE_NOT_ALLOWED`。

## 验证

```sh
go test ./...
go vet ./...
```
