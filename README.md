VPN 网关控制面在运行 IPsec IKEv2（RFC 7296）时，两端同时发起 Child SA 重协商（Simultaneous Rekey）极易因竞态导致双边同时删除唯一存活隧道或放行重放包。请为网关守护进程实现可导入的 Go IKEv2 Child SA 协调与数据面滑窗包（仅用标准库）。组件需维护双向 SPI 映射、流量选择器（TSi/TSr）交集窄化及 64 位扩展序列号（ESN）抗重放滑动窗口：当本端与对端同时处于 REKEY_SA 竞争态时，严格按双方最小 Nonce 字节序决胜，自动将败方新建 SA 标记为待删除并保持胜方 SA 承载流量；同时正确处理 DELETE 通知与延迟到达的 CREATE_CHILD_SA 响应交错、窗口跨 2^32 边界翻转时的最高位推断以及重复/过期序列号拒收。通过确定性状态机仿真测试与竞态检测验证同时重协商决胜、半关闭收尾、流量选择器窄化及 ESN 边界抗重放。

## 实现：`ikechild` 包

导入路径：`prescreen.local/ps-ffecf0f8fb/ikechild`，仅依赖 Go 标准库，所有导出类型并发安全。

- `Coordinator`（`ikechild/coordinator.go`）：事件驱动的 Child SA 状态机。
  - 双向 SPI 映射：`byLocalSPI`（本端入站 SPI）与 `byRemoteSPI`（对端入站 SPI，即本端出站填充的 SPI），另有永久 `spiHistory` 与 DELETE 墓碑 `tombstones`，保证 DELETE 先于/晚于 CREATE 到达时都能正确收敛。
  - 同时重协商仲裁：两个交叉 `CREATE_CHILD_SA` 请求的发起方 Nonce 经 `Arbitrate` 做字节序比较，较小者获胜；两端基于相同 Nonce 得到互补结论。败方候选 SA 立即置 `StateDeletePending` 并由 reaper 发出 DELETE；胜方 SA 激活并承载流量。仲裁在“交叉请求晚于本端响应处理”时仍会对账（必要时降级过早激活的本地候选）。
  - 交错消息：`Handle` 统一处理 CREATE 请求/响应、DELETE、INFORMATIONAL ACK；已删除 SA 的迟到响应不会复活；重复/未知 SPI 的 DELETE 幂等。
  - 半关闭：`BeginHalfClose` 立即关闭出站序号分配，入站 ESN 窗口继续 drain，DELETE/ACK 完成后解除映射。
- `TrafficSelector` / `NarrowSelectors`（`ikechild/ts.go`）：TSi/TSr 按地址族、协议、地址区间、端口区间做交集窄化，去重并排序。
- `ESNWindow` / `SeqCounter`（`ikechild/esn.go`）：RFC 4303 64 位 ESN 滑窗，低 32 位上线；`InferESN` 按窗口宽度推断 2^32 翻转后的高 32 位；位图记录窗口内偏移，`Check` 返回 `accept/replay/stale` 与完整 64 位序号。
- `Nonce` 决胜（`ikechild/nonce.go`）：`CompareNonce`/`Arbitrate`，规则对称且确定性。

## 验证

```sh
go build ./...
go vet ./...
go test -count=1 ./...
go test -race -count=1 ./...
```

测试包含：ESN 跨 2^32 有序翻转/乱序/小窗口过期/重放、TS 窄化表驱动、Nonce 决胜对称性；`sim_test.go` 用双节点确定性总线演练脚本化的极端交错顺序（DELETE 先于 ReKey 请求、延迟获胜响应、DELETE 先于迟到响应）；`stress_test.go` 以 1000 个固定种子随机投递顺序覆盖两种 Nonce 胜负；`race_test.go` 在 `-race` 下并发压测窗口与协调器。
