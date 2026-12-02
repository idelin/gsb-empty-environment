IPv6 园区与分支路由器运行 RIPng（RFC 2080）动态交换前缀路由表，但在链路断开引发无穷计数（Count-to-Infinity）时，若水平分割（Split Horizon）、毒性逆转（Poison Reverse）、180 秒失效计时器与 120 秒垃圾回收计时器协同出错，或 `0xFF` Next-Hop 路由表项解析偏差，会导致不可达前缀长期震荡。请为 IPv6 路由控制面实现可导入的 Go RIPng 协议编解码与路由表状态机包（仅用标准库）。包需按 RFC 2080 编解码含多条 20 字节 RTE（含 Next-Hop RTE 作用域切换规则与跳数 1..16 校验）的更新报文，实现每接口水平分割与毒性逆转通告构造、直连源链路本地地址校验、16 跳不可达标记及触发更新（Triggered Update）防抖抑制；同时由可注入虚拟时钟精确驱动 Timeout（180s 转不可达）与 Garbage-Collection（120s 物理删除）状态迁移。通过多节点断链无穷计数防护、Next-Hop RTE 继承与虚拟时钟老化测试验证快速收敛与零幽灵路由。

## ripng 包

`ripng/` 是仅依赖 Go 标准库的 RIPng（RFC 2080）协议编解码与路由表状态机包，导入路径为
`prescreen.local/ps-808f8b8d80/ripng`。

- `packet.go`：4 字节报文头 + 20 字节 RTE 的严格编解码；路由 RTE 跳数 1..16 校验（16 为不可达）、
  `0xFF` Next-Hop RTE 作用域切换（`::` 复位为报文源、非链路本地地址回退到源）、61 RTE/数据报分片。
- `clock.go`：可注入时钟接口，`RealClock` 用于生产，`VirtualClock` 手动推进，测试零真实等待。
- `engine.go` / `update.go` / `advertise.go`：Bellman-Ford 更新决策、每接口水平分割与毒性逆转、
  源链路本地地址校验、16 跳不可达标记、触发更新 1–5s 防抖与 2s 抑制窗口；
  虚拟时钟精确驱动 180s Timeout（转 metric 16）与 120s Garbage-Collection（物理删除）。

### 验证

```sh
go vet ./...
go test ./... -race -count=1 -cover
```

测试覆盖严格报文校验、Next-Hop 继承与跨接口作用域切换、虚拟时钟老化/复活、
触发更新防抖抑制，以及三节点断链下的无穷计数防护与零幽灵路由集成场景。
