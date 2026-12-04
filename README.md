# tus 1.0 可嵌入上传网关

仅使用 Go 标准库实现的 tus 1.0 服务端协议状态机与文件存储协调包。核心包名 `tus`，无第三方依赖。

## 功能

- 所有非 `OPTIONS` 请求强制校验 `Tus-Resumable: 1.0.0`。
- `POST` 支持 `Upload-Length` 或 `Upload-Defer-Length: 1`，两者互斥；延迟总长可在后续 `PATCH` 中声明一次，且不得小于当前偏移。
- 校验 `Upload-Metadata` 的 key 语法与 Base64 value。
- `Creation-With-Upload`：`POST` 携带 `application/offset+octet-stream` 首包数据。
- `PATCH` 严格校验 `Content-Type` 和 `Upload-Offset`；偏移不匹配返回 `409`，并回传当前 `Upload-Offset`。
- `Upload-Checksum` 支持 `md5`、`sha1`、`sha256`；摘要失配返回 `460`，载荷在写入前已校验，偏移与数据零污染。
- 同一上传的提交由分片锁互斥串行化，并发同偏移 `PATCH` 仅一个成功，另一个返回 `409`。
- `Concatenation`：`partial` 子分片独立上传且禁止作为完整文件下载；`final` 校验所有子分片存在、为 partial 且已完整上传，按 URL 顺序逻辑拼接，不复制数据。
- `final` 只读，子分片被冻结；对 `final` 或已引用子分片的 `PATCH` 返回 `403`。
- `HEAD` 返回准确 `Upload-Offset`、`Upload-Length` 或 `Upload-Defer-Length`、metadata、concat 与过期时间。
- `DELETE` 终止资源；`final` 删除会级联清理其子分片。
- 可配置过期时间与后台自动回收；子分片会继承 final 的过期时间。

## 快速开始

```go
package main

import (
	"log"
	"net/http"
	"time"

	"prescreen.local/ps-06b2272979"
)

func main() {
	server, err := tus.NewServer(tus.Config{
		Root:             "/data/tus",
		BasePath:         "/uploads",
		UploadExpiration: 24 * time.Hour,
		MaxUploadSize:    10 << 30,
	})
	if err != nil {
		log.Fatal(err)
	}
	defer server.Close()

	mux := http.NewServeMux()
	mux.Handle("/uploads", server.Handler())
	mux.Handle("/uploads/", server.Handler())
	log.Fatal(http.ListenAndServe(":8080", mux))
}
```

`Root` 为空时会创建临时目录并由 `Close` 删除。`BasePath` 默认 `/uploads`，用于生成 `Location` 和拼接响应中的 URL。

## 协议行为

| 场景 | 状态码 |
| --- | --- |
| 缺少/错误 `Tus-Resumable` | `412 Precondition Failed` |
| 创建参数、metadata、checksum 头非法 | `400 Bad Request` |
| `PATCH` Content-Type 不合法 | `415 Unsupported Media Type` |
| `Upload-Offset` 冲突 | `409 Conflict` |
| `Upload-Checksum` 失配 | `460 Checksum Mismatch` |
| 载荷超过已声明总长 | `413 Request Entity Too Large` |
| 对 final 或已冻结 partial 执行 `PATCH` | `403 Forbidden` |
| 读取 partial | `403 Forbidden` |
| 未知资源 | `404 Not Found` |

`OPTIONS` 返回 `Tus-Version`、`Tus-Extension`、`Tus-Checksum-Algorithm`，配置上限时返回 `Tus-Max-Size`。

## 存储与原子性

每个上传存放在 `Root/<upload-id>/`：

- `meta.json`：通过临时文件 `fsync` 后原子 `rename` 更新。
- `data`：已提交数据。
- `.payload-*`：网络载荷暂存；仅在偏移复检、长度检查和摘要校验全部通过后才追加到 `data`。

`PATCH` 在锁内再次校验偏移与长度。数据先 `fsync`，随后提交元数据；元数据提交失败或写入失败会将数据文件截断回旧偏移。校验失败发生在任何写入之前。

## 拼接语义

```http
POST /uploads
Upload-Concat: partial
Upload-Length: 100
```

子分片完整上传后：

```http
POST /uploads
Upload-Concat: final; /uploads/<id1> /uploads/<id2>
```

服务端校验每个子分片均为完整 `partial`，按声明顺序生成只读 final 元数据。`GET` final 时顺序读取子分片文件，不产生物理合并副本。

## 测试

```bash
go test ./...
go test -race ./...
go vet ./...
```

测试覆盖延迟定长、并发 `PATCH` 409、三种摘要校验与回滚、首包携数据、`partial/final` 校验与拼接、删除级联、过期回收及非法头拦截。
