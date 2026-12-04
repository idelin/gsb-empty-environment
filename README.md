软件供应链制品仓在接收 Nix NAR（Nix Archive）二进制归档流入库前，需要阻止攻击者借非零对齐填充字节夹带走私数据、利用乱序或重复目录键制造解析分歧，或通过符号链接逃逸解压根目录。请使用 Go 标准库编写可导入制品仓准入服务的 NAR 静态安全校验包，不依赖任何第三方模块。实现须严格校验小端 64 位字符串长度防溢出、8 字节边界补零字节全为零以及固定语法标记序列；在目录节点中强制要求条目 name 按字节序严格递增且无重复，拦截包含路径分隔符、相对跳转段或空字节的非法名称；校验 symlink 目标不逃逸归档根且不形成循环引用，并阻断文件 contents 截断或流尾多余垃圾字节。需编写完备 Go 单元测试覆盖规范归档与各类走私、逃逸样本。

---

## 实现说明

本仓库根目录即 `package nar`（模块路径 `formal.local/w05-cba026c175`），仅依赖 Go 标准库，实现了按 Nix 官方 NAR 文法（`nix-archive-1` 魔数、`(`/`)` 节点括号、`type`/`directory`/`regular`/`symlink`、`entry`/`name`/`node`、`executable`/``、`contents`、`target` 固定标记序列）的严格流式静态校验。

### 准入服务用法

```go
import nar "formal.local/w05-cba026c175"

report, err := nar.Validate(uploadStream) // 或 nar.ValidateBytes(data) / nar.ValidateFile(path)
if err != nil {
    var violation *nar.Violation
    if errors.As(err, &violation) {
        // violation.Code / violation.Offset / violation.Path 可直接用于审计与拒绝入库
        log.Printf("NAR rejected: %s at %d (%s): %v",
            violation.Code, violation.Offset, violation.Path, err)
        return err
    }
    return err // 底层 I/O 等非策略错误
}
// report.Root 为已校验的树；report.Find("bin/tool") 可定位节点
```

可选 `nar.ValidateWithOptions(r, nar.Options{...})` 提供 `MaxMetaString`、`MaxArchiveBytes` 与 `AllowAbsoluteSymlinks`（默认安全拒绝绝对符号链接目标）。

### 安全校验点

- 小端 `uint64` 长度先做有符号 64 位与上限校验，长度/填充算术不溢出；元数据字符串限量缓冲，文件 contents 分块消费且不驻留内存。
- 每条字符串记录的 8 字节边界补零逐字节校验，非零填充（含夹藏数据）返回 `bad-padding` 并给出精确偏移。
- 固定标记序列按文法严格匹配，任何缺标记、错顺序、未知类型、不平衡括号均返回 `syntax`/`truncated`。
- 目录条目 name 拒绝空串、NUL、`/`、`.`、`..`；同级 name 按原始字节比较，重复返回 `duplicate-entry`，非严格递增返回 `unsorted-entries`。
- 符号链接目标拒绝 NUL 与绝对路径；相对目标按链接所在目录做词法归一化，`..` 越出归档根返回 `symlink-escape`；符号链接依赖图做三色 DFS，成环返回 `symlink-cycle` 与完整链。
- contents 必须按声明长度与填充完整消费（截断返回 `truncated`）；根节点结束后出现任何字节返回 `trailing-data`。
- 所有拒绝均返回 `*nar.Violation`（`errors.Is(err, nar.ErrInvalid)` 成立），并携带稳定 `Code`、字节偏移与归档路径。

### 测试

```sh
go test ./... -count=1          # 全部单元测试 + 示例 + 种子语料 fuzz
go test ./... -race             # 竞态检测
go test -fuzz=FuzzValidate -fuzztime=30s ./...
go vet ./... && gofmt -l .
```

`nar_test.go` / `helpers_test.go` / `edge_test.go` / `fuzz_test.go` 覆盖：字节级黄金向量、完整规范树、空目录/空内容/根节点为普通文件或符号链接、大文件流式分块、魔数错误、各类非零填充走私、`2^64-8`/`MaxUint64` 长度溢出与各类截断、流尾垃圾、标记序列错乱、全部非法名称、乱序/重复/字节序语义、符号链接穿越（含嵌套与词法伪装）、绝对目标选项、自环/互环/跨目录环、资源上限、I/O 错误路径与任意字节 fuzz（无 panic）。
