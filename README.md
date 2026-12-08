策略编排运行时增量词法化模型生成的缩进敏感配置脚本时，任意字节切分常把行首空格与制表符混合缩进前缀、空白或纯注释行、物理反斜杠换行续接、圆方花括号内的隐式跨行屏蔽，以及嵌套了括号和格式说明符的三引号插值字符串劈开，若无法在流式途中增量判定行有效性与缩进栈退层就会造成下游语法错乱。请面向 Go 规则编译宿主交付仅依赖标准库的可导入流式词法状态机，在字节切片依次到达时准确吐出含精确字节区间与行列号的缩进增量、退缩进、逻辑换行、标识及字面量事件。遇到纯空行或注释行不得触发缩进栈变动，混合制表符与空格导致前缀不可比时立即报错，流结束时确定性闭合剩余退缩进层级。要求逐字节喂入、随机碎片喂入与整段喂入产生的词法流完全等价，常驻工作内存不超过 32 千字节，稳态词法派发达到基准零堆分配并通过竞态检测。

## Package

The implementation is the importable package `formal.local/w09-8d7d22d5e4`
(declared package name `indentlex`). It uses only the Go standard library.

## Streaming sink

Use a sink when the consumer is a parser or another push-style stage. `Feed`
dispatches every event before it returns and steady-state dispatch performs no
heap allocation.

```go
lex := indentlex.NewLexer(func(tok indentlex.Token) error {
    // tok.Start/tok.End are absolute, half-open byte offsets.
    // tok.Line/tok.Column and tok.EndLine/tok.EndColumn are one-based.
    return parser.Accept(tok)
})
if err := lex.Feed(chunk1); err != nil { /* positioned syntax error */ }
if err := lex.Feed(chunk2); err != nil { /* ... */ }
if err := lex.Finish(); err != nil { /* final string/bracket error */ }
```

## Pull mode

Without a sink, call `Next` after each `Feed` until it returns `false`, then
feed the next fragment. `Finish` schedules end-of-input events; pull the
remaining `Newline`/`Dedent` events and check `Err`.

```go
lex := indentlex.NewLexer()
for _, chunk := range chunks {
    if err := lex.Feed(chunk); err != nil { return err }
    for {
        tok, ok := lex.Next()
        if !ok { break }
        use(tok)
    }
}
if err := lex.Finish(); err != nil { return err }
for {
    tok, ok := lex.Next()
    if !ok { break }
    use(tok)
}
if err := lex.Err(); err != nil { return err }
```

For whole-input convenience, `indentlex.Tokens(src)` returns the complete
event slice. `indentlex.Lex(src, sink)` forwards a complete stream to a sink.
`Lexer.Reset` reuses a lexer without allocating a new one.

## Event contract

- `Indent`: span covers the leading indentation bytes.
- `Dedent`: zero-width at the start of the logical line, one event per level.
- `Newline`: logical newline, spanning `\n`, `\r`, or `\r\n`; may be synthetic
  and zero-width at EOF.
- `Identifier`, `Literal`, `Operator`: exact source spans. Numeric literals and
  quoted strings, including prefixes such as `f"""`, are `Literal`.
- Blank lines, comment-only lines, bracket-internal newlines and backslash
  continuations emit no `Newline` and do not change indentation.
- A line mixing spaces and tabs in its indentation prefix returns
  `*indentlex.LexError` with code `ErrorMixedIndent` immediately.

`Lexer` has a fixed working set below 32 KiB. The default limits are 1024
simultaneously open indentation levels and 1024 open brackets.
