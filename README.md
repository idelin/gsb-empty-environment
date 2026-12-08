推理网关对超大动态提示词模板执行流式词法切分时，模板中混用双大括号插值、控制语句定界、注释定界、逐字保留区块以及左侧或右侧空白裁切标记。难点在于当普通正文尾部出现连续空白后紧跟左裁切定界符时，先前积攒的空白必须被追溯消除，而如果紧跟的是非裁切标签或普通文本则又必须完整吐出，且切分边界随时可能落在定界符两三个字符的中间甚至保留区结束标签内部。请为 Go 网关宿主编写纯标准库可导入的流式模板词法状态机，处理跨块定界符识别、保留区内对非匹配结束标记的回退吐出、表达式内嵌引号字符串转义以及左右两侧空白裁切语义。必须保证待决空白与前瞻状态总占用不超过 8 千字节，不得把整段模板憋到流尾才吐词法单元，且 1 字节喂入与整块喂入产生的词法流与精确区间完全一致。

## 使用方式

本模块只依赖 Go 标准库。根包名为 `lexer`。

```go
// 整段输入
tokens, err := lexer.LexString("hello {{- name -}}")

// Pull 模式
lx := lexer.NewLexer(reader)
for {
	tok, err := lx.Next()
	if err == io.EOF {
		break
	}
	...
}

// Push 模式：调用方可按任意大小分块，包括每次一字节
lx := lexer.NewLexer()
for len(chunk) > 0 {
	n := min(len(chunk), 7)
	tokens, err := lx.Feed(chunk[:n])
	...
	chunk = chunk[n:]
}
tokens, err := lx.Finish()
```

`Token.Start`/`Token.End` 始终是原始模板中的精确半开字节区间
`[Start, End)`。普通标签通常整体输出为 `TokenVariable`、`TokenBlock`
或 `TokenComment`；超过内部 8 KiB 前瞻预算的单个标签会改为
`*Start`、若干 `*Body`、`*End` 的流式词法单元。Raw 区块正文是带
`Raw: true` 的 `TokenText`。

`TrimLeft`/`TrimRight` 对应 `{{-`、`-}}`、`{%-`、`-%}`、`{#-`、
`-#}`。普通长度（不超过 8 KiB）的待决空白会在看到左裁切标记时直接
丢弃；更长空白为维持内存上界会先输出标记为 `TrimEligible` 的文本块，
后续裁切标签的 `TrimStart` 会指出应从哪个绝对偏移开始删除。
