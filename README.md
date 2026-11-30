# BGP-4 / ADD-PATH 路由包

零外部依赖的 Go 包，面向 BGP-4 边界路由器路由引擎，覆盖：

- `UPDATE` 原始字节流及完整消息编解码，支持 `Withdrawn Routes`、全部属性标志和 `NLRI`。
- RFC 7911 `ADD-PATH`：撤销路由与可达 NLRI 两个方向可独立协商，每条前缀前精确编解码 4 字节 `PathID`。
- RFC 6793 §4.2.3：`AS_PATH` / `AS4_PATH` 合并、`AS_SET` 与 `AS_CONFED_*` 跳数规则、`AGGREGATOR` / `AS4_AGGREGATOR` 重建和本地 AS 环路检测。
- 确定性 Best-Path：MED 按首跳 AS 分组过滤，之后依次比较 `LOCAL_PREF`、有效 `AS_PATH`、`ORIGIN`、eBGP/iBGP、IGP 度量、`CLUSTER_LIST`、Originator/RouterID、对等体 IP。
- 线程安全的每 Peer `AdjRIBIn`，以 `(Prefix, PathID)` 为独立键。

## 快速使用

```go
import (
	"net/netip"

	"prescreen.local/ps-512327ddf7"
)

func decodeAndInstall(wire []byte, peer bgp.PeerInfo, rib *bgp.AdjRIBIn) error {
	opts := bgp.AddPathBoth(true)
	update, err := bgp.DecodeUpdate(wire, opts)
	if err != nil {
		return err
	}
	_, err = rib.ApplyUpdate(update, peer)
	return err
}

func selectRoute(rib *bgp.AdjRIBIn, prefix netip.Prefix) (*bgp.Path, error) {
	return rib.Best(prefix, bgp.BestPathOptions{AlwaysCompareMED: false})
}
```

`ApplyUpdate` 先处理撤销，再处理新增/替换；任一路径属性解析失败或合并后发现本地 AS 环路时，整个 UPDATE 原子回滚。撤销只删除精确的 `(Prefix, PathID)`，不会影响同前缀的其他 `PathID`。

## 测试

```sh
go test ./...
go test -race ./...
```

测试覆盖 4 字节 AS 跨旧路由器合并、`AS_SET`/`AS_CONFED_*` 计数、`AGGREGATOR` 重建、MED 非传递性下的输入顺序无关性、`ADD-PATH` 同前缀多路径增删、畸形属性长度和完整消息往返。
