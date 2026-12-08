代码助手后端在逐字推送长篇 Markdown 技术文档时，如果每收到几个字符就重头全量重建语法树，不仅吞吐崩塌，还会因未闭合代码块围栏抖动导致下游排版频繁错位。请为 Go 服务宿主开发仅依赖标准库的可导入增量块级状态机，支持标题、嵌套引用块、嵌套有序无序列表、变长反引号与波浪号代码块围栏及管道表格。状态机必须清晰区分已永久定型的提交块与尾部仍处于打开状态的推测块，每块到达后仅推进增量状态而禁止重扫已提交正文；准确处理四反引号围栏包裹三反引号示例、缩进与行尾空白对闭合围栏的判定以及行内切碎的 UTF-8 字符。要求任意 1 字节切分、随机变长切分与全文一次输入最终得到的块级结构树及已提交块事件流完全一致，数兆文档流下活跃栈与推测尾块常驻内存不超过 128 千字节。

## `blocksm` 增量块级状态机

实现位于 `blocksm/`，仅使用 Go 标准库，模块路径为
`formal.local/w09-88dbbdd1b0/blocksm`。

### 核心模型

- 解析器实现 `io.Writer`，通过 `Write`/`WriteString` 接收任意字节切片，
  `Close` 收尾并密封所有仍打开的块，`Reset` 复用实例。
- 已永久定型的块通过事件流输出（`OpenEvent`、`LeafEvent`、`CloseEvent`），
  解析器发出后不再保留、也绝不重扫这些字节。
- 解析器只持有两类状态：活跃容器栈（引用块、列表/列表项）与唯一一个
  尾部推测叶子（段落、围栏代码或表格），可由 `OpenTail` 查看。
- `BuildTree(events, tail)` 把提交事件流与推测尾块重建成独立的块结构树。

### 支持的块结构

- ATX 标题（`#`–`######`）与 setext 标题（`===` / `---`）
- 任意深度嵌套的引用块（`>`）与有序/无序列表（`-`、`+`、`*`、`1.`、`1)`）
- 变长反引号/波浪号围栏代码块，支持四反引号包裹三反引号示例
- 管道表格，分隔行驱动列对齐（左/中/右）
- 主题分隔线（`---`、`***`、`___`）与普通段落

### 确定性与内存保证

- 所有结构判定与缓冲切片只取决于字节位置和语法，与 `Write` 切分无关；
  跨写入的 UTF-8 多字节序列、CR/CRLF/LF 行尾都会被正确拼接，1 字节、随机
  变长与整文输入产生逐字节相同的事件流与结构树（见 `TestFuzzChunkBoundaries`）。
- 单块缓冲超过 `FlushLimit`（默认 32 KiB）即在 rune 边界流式提交；
  `MemoryBytes` 报告常驻占用，36 MiB 压测文档峰值约 29 KiB，深嵌套栈约 6.5 KiB，
  均远低于 128 KiB（见 `memory_test.go`）。

### 最小用法

```go
var events []blocksm.Event
p := blocksm.NewParser(blocksm.WithEventHandler(func(ev blocksm.Event) {
    events = append(events, ev)
}))
io.Copy(p, requestBody) // 任意分块
p.Close()
tree := blocksm.BuildTree(events, p.OpenTail()) // Close 后 tail 传 nil
```
