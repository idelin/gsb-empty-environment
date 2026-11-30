# MQTT 5.0 QoS 2 会话状态机

一个无传输层依赖、可直接导入的 Go 包，实现 MQTT 5.0 的 QoS 1/2
会话状态机、精确一次投递、`Receive Maximum` 流量控制、断线重连和会话
持久化。协议核心位于模块根包 `qos2`；`mqttqos` 子包提供同名类型/函数
的兼容转发。

## 核心保证

- **发送窗口**：处于 `AwaitingPUBACK`、`AwaitingPUBREC`、`AwaitingPUBCOMP`
  的 QoS 1/2 报文数永不超过对端 `Receive Maximum`；超限消息按 FIFO
  停留在待发队列，槽位释放后自动出队。
- **PUBREC 分叉**：原因码 `<0x80` 进入释放态并发送 `PUBREL`，在收到
  `PUBCOMP` 前继续占用窗口槽位；原因码 `>=0x80` 立即终止投递、释放
  PacketID 与槽位，绝不发送 `PUBREL`。
- **接收端精确一次**：新 PacketID 的 QoS 2 `PUBLISH` 只向上层交付一次并
  锁存；`PUBREL` 前收到同 PacketID 的重传只回 `PUBREC`；`PUBREL` 后回
  `PUBCOMP` 并释放锁存。未知 ID 的 `PUBREL` 回 `PUBCOMP(0x92)`。
- **重连顺序**：`Connect(false, rm)` 先按首次发送顺序重发未获 `PUBREC` 的
  `PUBLISH(DUP=1)` 和已获 `PUBREC` 的 `PUBREL`，之后才发送队列中的新报文。
- **Clean Start**：`Connect(true, rm)` 清空发送端在途、待发队列、PacketID
  分配游标以及接收端全部锁存状态。
- **PacketID 池**：1..65535，单调递增分配，绕回后回收已释放 ID；刚释放的
  ID 不会被立即复用，降低陈旧 ACK 命中新事务的概率。

## 快速使用

```go
package main

import (
	"fmt"

	qos2 "prescreen.local/ps-ab5ed0ceb6"
)

func main() {
	client := qos2.NewSession(qos2.Config{
		PeerReceiveMaximum: 10, // 对端 CONNECT/CONNACK 中的 Receive Maximum
		ReceiveMaximum:     10, // 本端通告给对端的上行窗口
	})
	server := qos2.NewSession(qos2.Config{ReceiveMaximum: 10})

	msg := qos2.Message{
		Topic:   "iot/device-1/temperature",
		Payload: []byte("21.5"),
		QoS:     qos2.QoS2,
	}
	res, err := client.Publish(msg)
	if err != nil {
		panic(err)
	}

	// 实际使用时把 Out 中的报文写入网络；这里直接做一个双向事件循环。
	toClient := res.Out
	for len(toClient) > 0 {
		p := toClient[0]
		toClient = toClient[1:]

		serverResult, err := server.Handle(p)
		if err != nil {
			panic(err)
		}
		for _, delivered := range serverResult.Delivered {
			fmt.Printf("delivered exactly once: %s = %s\n",
				delivered.Topic, delivered.Payload)
		}

		for _, ack := range serverResult.Out {
			clientResult, err := client.Handle(ack)
			if err != nil {
				panic(err)
			}
			toClient = append(toClient, clientResult.Out...)
		}
	}
}
```

## 断线、重连与持久化

```go
// 断线：保留会话状态。
client.Disconnect()

// 断线期间仍可提交，报文进入待发队列。
client.Publish(otherMsg)

// CleanStart=false：按原顺序重发未完成事务，再发送新报文。
out, _ := client.Connect(false, 10)

// CleanStart=true：丢弃全部旧会话状态（在途、待发、锁存、PacketID 游标）。
out, _ = client.Connect(true, 10)
```

持久化使用版本化 JSON：

```go
data, err := client.MarshalBinary()
// ... 保存到磁盘或数据库 ...
restored := qos2.NewSession(qos2.Config{StartDisconnected: true})
err = restored.UnmarshalBinary(data)
// 恢复后一定处于断线态；调用 Connect(false, rm) 才会按原顺序重发。
```

对应的分体接口为 `Sender.Snapshot/Restore` 与
`Receiver.Snapshot/Restore`。

## 主要 API

- `NewSession(Config) *Session`：组合收发两端。
- `Session.Publish(Message) (Result, error)`：提交消息；`Result.Out` 为需写入
  传输层的报文，`Result.PacketID` 在立即发送时非零。
- `Session.Handle(Packet) (Result, error)`：处理入站 `PUBLISH/PUBACK/PUBREC/
  PUBREL/PUBCOMP/DISCONNECT`；`Result.Delivered` 是本次向上层交付的消息。
- `Session.Connect(cleanStart, peerReceiveMaximum) ([]Packet, error)`。
- `Session.Disconnect()`。
- `Session.SetPeerReceiveMaximum` / `SetLocalReceiveMaximum`。
- `Session.InFlightCount` / `QueuedCount` / `PendingCount`：窗口、队列、
  接收端锁存的实时计数。
- `NewSender` / `NewReceiver` / `NewPacketIDPool`：可单独使用和测试的分体组件。

完整契约写在 `doc.go` 的包注释中。

## 测试

测试覆盖四步握手、`PUBREC` 成功/失败分叉、成功 `PUBREC` 占用窗口、
满窗排队、乱序 ACK、接收端重复抑制、`CleanStart` 清理、快照恢复、
PacketID 全空间回收，以及 12 组带 35% 丢包、乱序、三轮断线重连的事件流
仿真；每组仿真都断言每条消息恰好交付一次且窗口计数永不超限。

```sh
go test -race ./...
go vet ./...
```
