# jsonstream

根包 `jsonstream` 是仅依赖 Go 标准库的增量 JSON 路径抽取状态机，适合编排网关逐块消费模型输出的函数参数。

## 快速使用

```go
package main

import (
	"errors"
	"fmt"

	"formal.local/w09-3405b15eb8"
)

func main() {
	extractor := jsonstream.New()

	_ = extractor.OnString("$.arguments.query", func(path []byte, delta []byte) {
		// path/delta 仅在回调期间有效；需要保留时先 copy。
		fmt.Printf("%s: %s\n", path, delta)
	})

	_ = extractor.OnScalar("$.arguments.limit", func(path []byte, value any) {
		fmt.Printf("%s = %#v\n", path, value)
	})

	chunks := [][]byte{
		[]byte(`{"arguments":{"query":"你好 `),
		[]byte(`\uD83D\uDE00`),
		[]byte(`","limit":10}}`),
	}
	for _, chunk := range chunks {
		if err := extractor.Feed(chunk); err != nil {
			var parseErr *jsonstream.ParseError
			if errors.As(err, &parseErr) {
				fmt.Println(parseErr.Offset, parseErr.Reason)
			}
			panic(err)
		}
	}
	if err := extractor.Close(); err != nil {
		panic(err)
	}
}
```

字符串回调的粒度是一个已完整解码的合法 UTF-8 符文。原始多字节序列、`\uXXXX`、高低代理对都会在内部暂存到完整后再派发；因此单字节切分、随机切分和整段输入得到的回调序列一致。

## 路径表达式

- `$`：根值。
- `$.field`、`$.field.sub`：精确对象字段。
- `$["field"]`：含特殊字符的对象字段。
- `$[0]`：精确数组下标。
- `$[*]` 或 `$.*`：任意对象字段或数组元素。
- `$..field`：任意后代深度的同名字段。
- `$..*`：任意后代路径。

## 错误位置

所有词法/编码错误返回 `*jsonstream.ParseError`，其中 `Offset` 是逻辑字节流中的零基字节偏移，并附带一行/一列坐标。覆盖非法 UTF-8、损坏转义、非法代理对、尾随逗号、根对象闭合后的尾随数据和 EOF 截断。

## 验证

```sh
gofmt -l .
go vet ./...
go test ./... -count=1
go test -race ./... -count=1
go test ./... -run '^$' -bench . -benchmem
```

`BenchmarkStringDispatch`、`BenchmarkStringDispatchOneByteChunks` 和 `BenchmarkLargeStringDispatch` 在稳态复用 `Extractor` 缓冲区时均报告 `0 B/op`、`0 allocs/op`。
