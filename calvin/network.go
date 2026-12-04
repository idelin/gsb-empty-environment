package calvin

import (
	"math/rand"
	"sync"
	"sync/atomic"
	"time"
)

// ReadMessage 是一次跨分片读结果路由消息。
//
// 读属分片对事务 TxnID 的 Key 完成本地读后，把该消息发送给事务的所有
// 参与分片；接收方据此聚合读视图。每个 (TxnID, Key) 对只会有一条消息。
type ReadMessage struct {
	TxnID         string
	Key           string
	Value         []byte
	Version       uint64
	FromPartition int
}

// Network 是副本内部分片之间的网络抽象。
// 生产实现可以替换为真实 RPC；测试使用 [SimNetwork] 注入乱序延迟。
type Network interface {
	// Send 把消息投递到 toPartition 分区的接收通道。
	Send(toPartition int, msg ReadMessage)
	// Recv 返回指定分区的接收通道。
	Recv(partition int) <-chan ReadMessage
}

// SimNetwork 是带随机延迟的模拟网络，用于在测试中制造分片间消息乱序。
//
// 每条消息由独立 goroutine 等待一个 [0, MaxDelay] 的随机抖动后投递，
// 因此先发消息可能后到；不同副本使用不同随机种子即可模拟各自独立的
// 乱序环境。网络只改变消息到达时机，不改变消息内容，也不丢消息。
type SimNetwork struct {
	numPartitions int
	chans         []chan ReadMessage
	rngMu         sync.Mutex
	rng           *rand.Rand
	maxDelay      time.Duration

	stopCh chan struct{}
	wg     sync.WaitGroup
	closed atomic.Bool

	sent       atomic.Int64
	inversions atomic.Int64
	// perTargetSeq 记录每个目标分区上消息的发送序号与已投递最大序号，
	// 用于统计真实发生的乱序（逆序）次数。
	seqMu        sync.Mutex
	sendSeq      []int64
	deliveredSeq []int64
}

// NewSimNetwork 创建 numPartitions 个分区的模拟网络。
// seed 为随机源种子（各副本应不同），maxDelay 为单条消息的最大抖动延迟；
// maxDelay 为 0 时退化为保序即时投递，可用于对照测试。
func NewSimNetwork(numPartitions int, seed int64, maxDelay time.Duration) *SimNetwork {
	n := &SimNetwork{
		numPartitions: numPartitions,
		chans:         make([]chan ReadMessage, numPartitions),
		rng:           rand.New(rand.NewSource(seed)),
		maxDelay:      maxDelay,
		stopCh:        make(chan struct{}),
		sendSeq:       make([]int64, numPartitions),
		deliveredSeq:  make([]int64, numPartitions),
	}
	for i := range n.chans {
		n.chans[i] = make(chan ReadMessage, 4096)
	}
	return n
}

// Send 实现 [Network]，消息经随机延迟后入目标分区的接收队列。
func (n *SimNetwork) Send(toPartition int, msg ReadMessage) {
	if toPartition < 0 || toPartition >= n.numPartitions {
		panic("calvin: SimNetwork.Send target partition out of range")
	}
	n.seqMu.Lock()
	n.sendSeq[toPartition]++
	seq := n.sendSeq[toPartition]
	n.seqMu.Unlock()
	n.sent.Add(1)

	n.rngMu.Lock()
	delay := time.Duration(n.rng.Int63n(int64(n.maxDelay) + 1))
	n.rngMu.Unlock()

	n.wg.Add(1)
	go func() {
		defer n.wg.Done()
		t := time.NewTimer(delay)
		defer t.Stop()
		select {
		case <-t.C:
		case <-n.stopCh:
			// 关闭路径：立即投递，保证没有消息丢失。
		}
		n.chans[toPartition] <- msg

		n.seqMu.Lock()
		if seq < n.deliveredSeq[toPartition] {
			n.inversions.Add(1)
		}
		if seq > n.deliveredSeq[toPartition] {
			n.deliveredSeq[toPartition] = seq
		}
		n.seqMu.Unlock()
	}()
}

// Recv 实现 [Network]。
func (n *SimNetwork) Recv(partition int) <-chan ReadMessage {
	if partition < 0 || partition >= n.numPartitions {
		panic("calvin: SimNetwork.Recv partition out of range")
	}
	return n.chans[partition]
}

// Close 等待所有在途消息投递完成并回收 goroutine，可重复调用。
func (n *SimNetwork) Close() {
	if !n.closed.CompareAndSwap(false, true) {
		return
	}
	close(n.stopCh)
	n.wg.Wait()
	for _, ch := range n.chans {
		close(ch)
	}
}

// SentCount 返回累计发送的消息数。
func (n *SimNetwork) SentCount() int64 { return n.sent.Load() }

// InversionCount 返回观测到的逆序投递次数（大于 0 即证明网络确实发生了乱序）。
func (n *SimNetwork) InversionCount() int64 { return n.inversions.Load() }
