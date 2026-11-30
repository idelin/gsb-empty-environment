# memmount — 分层内存挂载视图重构与细粒度恢复验证

本模块为 Go 恢复验证宿主提供一个**严格只处理内存清单与日志**的可导入包
`formal.local/w01-35f1bd1976/memmount`。它不接触内核、文件系统或网络：挂载视图是
一张「相对路径 → 不可变内容对象绑定」的纯内存映射。

## 背景威胁

容器/快照服务按相对路径与共享域层次恢复内存挂载视图时，若恢复日志存在多段连续缺失
（仅两端保留已签检查点状态），攻击者可能趁缺段期间通过：

- 同名重建挂载（same-name remount）替换底层不可变内容对象；
- 跨边界符号链接 / 硬链接别名混淆解析目标；
- 调整只读字节子区间覆盖或放宽读/写/执行掩码制造权限回流；

来掩盖内容对象替换与权限回流。本包的验证器**禁止**把任何可能发生于缺失窗内的别名
改指误判为安全继承。

## 包结构

| 文件 | 职责 |
| --- | --- |
| `types.go` | 掩码、`Range [offset,len)`、传播属性、对象 ID、节点与操作原语、判定枚举 |
| `paths.go` | 相对路径规范化、`..` 越界拒绝、边界子树判定 |
| `world.go` | 纯内存视图、符号链接解析（含环路/边界）、传播域根与属性继承、操作语义 |
| `log.go` | 日志步骤、部分签名检查点、带作用域与允许原语集的缺失窗、有限论域 |
| `enumerator.go` | **短日志全枚举参考语义**：枚举所有与检查点相容的缺窗补全历史 |
| `abstract.go` | 三值（具体/变体/缺失）抽象分析引擎，按原语与作用域精确传播不确定性 |
| `policy.go` | 收紧策略、`Recoverable / Unknown / Denied` 判定与双引擎入口 |
| `credential.go` | 子区间凭证签发与按 `(对象, 区间)` 精准失效，不做整树清空 |
| `verify.go` | 清单密码摘要链、父摘要绑定、宿主签名/验签接口与 HMAC 内存实现 |

## 判定规则

1. **全历史确定**：唯有在所有与全部检查点相容的缺窗补全历史下，目标句柄解析出的
   不可变对象 ID、逻辑子区间、有效保护位与传播属性完全一致，才可能恢复。
2. **任何分支不确定 → `Unknown`**：存在历史间分歧、解析失败或别名可能改指时，
   一律返回 `Unknown`，绝不签发凭证。
3. **确定但越权 → `Denied`**：所有历史收敛到同一绑定，但其掩码/对象/区间违反收紧
   策略时返回 `Denied`（区别于不确定）。
4. **因果旁支不误杀**：每个缺窗带签名边界 `Scope` 与允许原语集；作用域之外、且
   原语不可达的挂载分支保持可恢复。
5. **精准失效**：策略收紧后按 `(ObjectID, Range)` 重叠撤销凭证，其他对象、不相交
   区间与无因果分支的凭证继续有效。

## 双引擎核对

- `Engine.Analyze`：三值抽象引擎，线性时间、可用于长日志；
- `Engine.AnalyzeReference`：在有限论域上做短日志**全枚举**，交集所有相容历史的
  解析结果，作为参考真值。

`differential_test.go` 用固定种子生成 80+ 随机短日志，逐查询对拍两引擎，确保抽象
引擎永远不会在参考引擎看到分歧时签发凭证（健全性）。

## 最小用法

```go
world := memmount.NewWorld()
_ = world.Apply(memount.Op{
    Kind: memmount.OpMount, Path: "svc/data",
    Node: memmount.Node{
        Kind: memmount.KindRegular, Object: "obj-data",
        Range: memmount.Range{Offset: 0, Len: 4096},
        Mask: memmount.MaskRead, Propagation: memmount.PropPrivate,
    },
})

var log memmount.Log
log.AppendGap(memmount.Gap{
    AllowedOps: []memmount.OpKind{memmount.OpMount, memmount.OpRemove},
    Scope:      "svc",
    Entry: memmount.Checkpoint{ /* ...签入状态... */ },
    Exit:  memmount.Checkpoint{ /* ...签出状态... */ },
})

eng := memmount.DefaultEngine()
policy := memmount.Policy{MaxMask: memmount.MaskRead}
result := eng.Analyze(world, log, memmount.Query{Path: "svc/data"}, policy)

store := memmount.NewCredentialStore()
cred, err := store.Issue(result) // 仅 Recoverable 可签发
store.RevokeRange("obj-data", memmount.Range{Offset: 4000, Len: 100})
```

可运行的端到端示例见 `memmount/example_test.go`。

## 测试

```sh
go test ./...        # 单元 + 双引擎对拍 + 示例
go test -race ./...  # 竞态检测
go vet ./...         # 静态检查
```
