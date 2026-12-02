# 分层 Datalog 编译与半朴素求值包

`datalog` 是一个仅依赖 Go 标准库的可导入包，实现带分层否定（Stratified
Negation）的 Datalog 编译器与求值器，适用于静态程序分析、网络策略验证与
知识图谱推理等场景。

## 编译流水线

1. **安全性检查（范围受限）**：规则头、内置约束中的每个变量都必须在某个
   正体文字中受限，避免对无穷域进行推导；违反时返回包装了 `ErrUnsafe` 的错误。
2. **谓词依赖图**：对每条规则建立 `头谓词 -> 体谓词` 的依赖边，否定文字
   标记为负边。
3. **Tarjan SCC 分解**：`stratify.go` 使用 Tarjan 强连通分量算法识别递归环
   （含互递归谓词集合）。
4. **可分层判定**：任意 SCC 内存在负依赖边即判定为不可分层，返回包装了
   `ErrNonStratifiable` 的错误。
5. **拓扑分层**：在 SCC 缩点 DAG 上做最长路径分层，被否定谓词严格处于
   更低层；求值按层自底向上进行。

## 求值策略

- **半朴素（`Compiled.Eval`，默认）**：每个 SCC 先做一轮单次基线求值得到
  初始 `ΔR`，之后每轮只将上一轮的增量事实与全量关系做多路连接，已见事实
  永不重复连接，直到不动点。
- **朴素（`Compiled.EvalNaive`）**：每轮全量重推直到不动点，与半朴素共用
  同一套连接/合一代码，用于对拍验证完备性。
- 关系带单列哈希索引，常量位置探测避免全表扫描；`Stats.Probes` 以“检查过
  的元组数”独立度量重复推导开销。
- 支持 `= != < <= > >=` 等值/不等值约束、否定即集合成员测试、互递归。

## 用法

```go
prog, _ := datalog.ParseProgram(`
    edge(1, 2). edge(2, 3).
    path(X, Y) :- edge(X, Y).
    path(X, Y) :- edge(X, Z), path(Z, Y).
`)
compiled, err := prog.Compile()           // 安全检查 + Tarjan 分层
db, stats, err := compiled.Eval(nil)      // 半朴素求值
for _, fact := range datalog.Query(db, "path") {
    fmt.Println(fact)
}
```

也可以不使用解析器，直接用 `NewAtom` / `V` / `C` / `Rule` 以编程方式构造
规则后调用 `datalog.Compile(rules)`。

## 测试

`go test ./...` 覆盖：互递归、多层否定、非分层环路拦截、规则安全性、等值/
不等值约束、朴素与半朴素不动点对拍（结果完全一致）、链式传递闭包上的增量
加速（n=80 时探测数约降低 27 倍）、随机图差分与确定性输出。
