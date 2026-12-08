张量编译器后端服务增量接入大型多方言计算图文本中间表示（MLIR 风格通用汇编流）时，网络分片会在任意字节处劈开嵌套区域花括号、基本块标签与前驱参数列表、带方言前缀的算子及类型别名引用、尖括号包裹的张量维度与仿射映射表达式、双引号转义字面量，以及携带十六进制原始字节载荷的密集张量属性；一旦跨块丢失区域嵌套栈、仿射定界层级或十六进制半字节对齐状态，就会导致属性字典错位或超大张量载荷撑爆内存。请为该编译器宿主实现仅依赖 Go 标准库的可导入流式词法与结构事件状态机，在字节片抵达时实时派发区域开闭、基本块入口、算子头、属性键值及流式分片解码后的密集张量字节块事件并附带精确字节区间与 1 起算行列号，在首次遭遇未闭合区域、仿射括号错配、奇数长度十六进制载荷、非法转义或非法标识符的精确字节位置立即报错中止。要求单字节喂入、随机素数分片与整段输入生成的事件序列及错误偏移完全等价，严禁缓存整份输入或整块张量载荷（常驻内部状态与单行工作缓冲总上限不超过 64 千字节），稳态派发接近零堆内存分配并通过竞态检测。

## 实现：`mlirstream`

仅依赖 Go 标准库的可导入流式词法/结构事件状态机，位于 `mlirstream/`。

### 事件

通过 `Handler` 实时回调以下事件，每个事件携带半开字节区间 `Range` 与 1 起算行列号：

- `EvRegionOpen` / `EvRegionClose`：区域花括号（含嵌套栈层级）
- `EvBlockEntry`：基本块标签（标签起点到冒号）
- `EvOpHeader`：算子头（裸标识符或通用汇编码引号名）
- `EvAttrKey` / `EvAttrValue`：属性字典键与标量终值
- `EvDenseStart` / `EvDenseBytes` / `EvDenseEnd`：`dense<"hex...">` 流式解码，
  十六进制按半字节配对，按固定 4 KiB 块派发解码后的原始字节

### 错误中止

首个非法字节即中止并返回 `*Error`（含 `ErrorKind`、精确偏移与行列号）：
未闭合区域、未闭合定界符/字符串、定界符错配、奇数长度十六进制、非法转义、
非法标识符、嵌套/缓冲上限、块标签缺冒号、Handler 主动中止。中止后拒绝继续写入。

### 流式与内存保证

- 状态机逐字节推进，单字节、任意素数/随机分片、整段输入产生完全相同的事件序列与错误偏移
  （由 `TestShardEquivalence`、`TestRandomShardEquivalence`、`TestErrorShardEquivalence` 覆盖）
- 不缓存整份输入或整块张量载荷；所有内部存储为固定数组，常驻约 36 KiB，硬上限低于 64 KiB
  （`ResidentBytes()`，`TestResidentLimit` 用 200 KB 载荷验证不增长）
- 稳态 `Reset`+喂入+关闭每轮堆分配 ≤ 1（`TestSteadyStateAllocs`），通过 `-race`（`TestConcurrentRace`）

### 用法

```go
l := mlirstream.New(mlirstream.HandlerFunc(func(ev mlirstream.Event) error {
    // ev.Kind / ev.Range / ev.Text / ev.Payload
    return nil
}))
_, err := l.Write(chunk) // 可任意次数、任意大小
err = l.Close()          // 校验未闭合结构
```

注意：`Event.Text` 与 `Event.Payload` 别名内部缓冲，仅在回调期间有效，需要保留请自行拷贝。
