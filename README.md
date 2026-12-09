知识图谱增强推理网关的 Go 请求前置宿主需要流式解析超大型 W3C SPARQL 1.1 批量查询与更新脚本。线上频繁暴露三类故障：规范要求 \uXXXX 与 \UXXXXXXXX 码点转义在词法切分前全局生效（可落在关键字、IRI 或定界符内部），分片劈开转义序列或四种引号字面量（单双引号及三单、三双引号）时，词法边界常被误判并截断多行文本；BASE 与 PREFIX 声明、含反斜杠局部转义的限定名（PN_LOCAL_ESC）、语言标签、数据类型后缀、空白节点、属性路径及嵌套图模式与分号分隔的更新语句交错出现，跨片到达时前缀错绑、花括号失衡频发；面对百兆级批量脚本，整文缓冲建树造成内存剧烈飙升。请为该 Go 宿主交付可导入的 SPARQL 1.1 流式解析包，增量消费任意切分字节并实时派发声明、前缀展开 IRI、规范化字面量、图模式与子查询边界及语句事件。最终行为须保证：任意字节切分与完整读取产出的事件序列、展开值及行列字节坐标严格一致；遇到 IRI 非法字符、无效码点转义、未闭合多行引号、未声明前缀或语法错配时，在首个违规字节精准报告位置与错误类别并安全中止，无 panic；消费超大脚本时常驻内存不超过 64 MB，单核吞吐不低于 130 MB/s。

## 实现说明

根目录包名为 `sparql`，导入路径为 `formal.local/w10b2-a94ce5fc00`。核心入口：

- `sparql.NewParser(handler)` 返回实现 `io.Writer` 的增量解析器；按任意字节块调用 `Write`，最后调用 `Close`。
- `sparql.ParseReader` 与 `sparql.ParseBytes` 提供一次性流式/内存便捷入口。
- `Handler` 接收 `Event`，覆盖 `BASE`/`PREFIX` 声明、展开后的 IRI/限定名、规范化字面量、变量、空白节点、关键字、标点、注释、语句边界、图分组和子查询边界。
- `*sparql.ParseError` 提供稳定 `ErrorKind` 与原始字节坐标；`sparql.AsParseError` 可提取错误。

解析器只保留当前词素、跨片转义/引号/双字符运算符状态、前缀绑定和结构栈，不缓冲整文或构建 AST。`sparql_test.go` 覆盖全部字节切分一致性、四种引号、`\u`/`\U` 跨片、PN_LOCAL_ESC、前缀展开、错误位置、嵌套子查询和随机片段；`fuzz_test.go` 提供模糊测试；`bench_test.go` 提供百兆重复脚本基准。

验证命令：

```sh
GOCACHE="$TMPDIR/gocache" go test ./... -count=1
GOCACHE="$TMPDIR/gocache" go test -run '^$' -bench '^BenchmarkParseRepeatedScript$' -benchtime=1x ./...
```
