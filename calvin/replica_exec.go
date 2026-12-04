package calvin

import (
	"context"
	"fmt"
	"sort"
	"sync"
)

// startPumps 为每个分区启动一个消息泵，把网络消息分发到对应事务的聚合器。
// 返回的停止通道由调用方在全部 worker 结束后关闭，泵随之排空退出。
func (r *Replica) startPumps(runtimes []*txnRuntime) chan struct{} {
	stop := make(chan struct{})
	indexByID := make(map[string]*txnRuntime, len(runtimes))
	for _, rt := range runtimes {
		indexByID[rt.spec.id] = rt
	}
	var wg sync.WaitGroup
	for pid := 0; pid < r.numPartitions; pid++ {
		wg.Add(1)
		go func(partition int) {
			defer wg.Done()
			ch := r.net.Recv(partition)
			for {
				select {
				case <-stop:
					// 停止信号后仍排空通道中已到达的消息，避免丢读。
					for {
						select {
						case msg, ok := <-ch:
							if !ok {
								return
							}
							if rt, ok := indexByID[msg.TxnID]; ok {
								r.deliver(rt, msg)
							}
						default:
							return
						}
					}
				case msg, ok := <-ch:
					if !ok {
						return
					}
					if rt, ok := indexByID[msg.TxnID]; ok {
						r.deliver(rt, msg)
					}
				}
			}
		}(pid)
	}
	go func() { wg.Wait() }()
	return stop
}

// deliver 把一条读消息放入事务聚合器；收齐全部读键后关闭就绪通道。
func (r *Replica) deliver(rt *txnRuntime, msg ReadMessage) {
	rt.collectedMu.Lock()
	if _, dup := rt.collected[msg.Key]; dup {
		rt.collectedMu.Unlock()
		return
	}
	rt.collected[msg.Key] = KV{Key: msg.Key, Value: msg.Value, Version: msg.Version}
	n := len(rt.collected)
	expected := rt.expected
	rt.collectedMu.Unlock()
	if n >= expected {
		rt.readyOnce.Do(func() { close(rt.readyCh) })
	}
}

// executeTxn 执行单个事务在其所有参与分区上的完整生命周期。
func (r *Replica) executeTxn(ctx context.Context, rt *txnRuntime) {
	spec := rt.spec
	rt.result.ID = spec.id

	if spec.reconAbort {
		rt.result.Aborted = true
		rt.result.AbortReason = spec.abortReason
		return
	}

	defer func() {
		if rec := recover(); rec != nil {
			rt.result.Error = fmt.Errorf("calvin: transaction %s panicked: %v", spec.id, rec)
		}
		// 无论成功、失败或中止都释放本事务在全部分区的锁，保证后续全序事务推进。
		for _, pid := range rt.partitions {
			r.partitions[pid].locks.ReleaseAll(spec.id)
		}
	}()

	// 按参与分区顺序等待锁授予，然后本地读并向所有参与分片路由读结果。
	for _, pid := range rt.partitions {
		if err := r.localPhase(ctx, rt, pid); err != nil {
			rt.result.Error = err
			return
		}
	}

	// 远程写属/读属分片阻塞等待全部跨分片读结果到达（无读键时立即就绪）。
	select {
	case <-rt.readyCh:
	case <-ctx.Done():
		rt.result.Error = ctx.Err()
		return
	}

	// 侦察事务锁内复核：任一侦察读键版本已变则确定性中止，所有副本结论一致。
	if spec.isRecon {
		if reason, changed := r.reconCheck(rt); changed {
			rt.result.Aborted = true
			rt.result.AbortReason = reason
			return
		}
	}

	reads, absent := r.sortedReads(rt)

	var writes map[string][]byte
	if spec.procedure != nil {
		out, err := spec.procedure(reads, absent)
		if err != nil {
			rt.result.Error = err
			return
		}
		writes = out
	} else {
		// 未提供存储过程（典型为侦察事务）：直接提交侦察阶段确定的写集。
		writes = spec.writeValues
	}
	if writes == nil {
		writes = map[string][]byte{}
	}

	if err := r.applyWrites(rt, writes); err != nil {
		rt.result.Error = err
		return
	}
}

// localPhase 在分区 pid 上等待本事务全部本地锁授予，执行本地读并广播。
func (r *Replica) localPhase(ctx context.Context, rt *txnRuntime, pid int) error {
	spec := rt.spec
	p := r.partitions[pid]

	// 收集本事务在该分区上的全部锁授予通道并逐一等待。
	// 授予顺序由 LockManager 按全序决定，这里的等待不会产生环路。
	var waits []<-chan struct{}
	for _, entry := range spec.reads {
		if rt.readOwners[entry.Key] != pid {
			continue
		}
		if g := p.locks.waitChannel(spec.id, entry.Key); g != nil {
			waits = append(waits, g)
		}
	}
	for _, key := range spec.writes {
		if r.PartitionOf(key) != pid {
			continue
		}
		if _, isRead := readContains(spec.reads, key); isRead {
			continue // 读循环中已入队（X 或 S）
		}
		if g := p.locks.waitChannel(spec.id, key); g != nil {
			waits = append(waits, g)
		}
	}
	for _, g := range waits {
		select {
		case <-g:
		case <-ctx.Done():
			return ctx.Err()
		}
	}

	// 本地拥有的活跃读键：在锁保护下读取当前值，然后路由给所有参与分片。
	for _, entry := range spec.reads {
		if rt.readOwners[entry.Key] != pid {
			continue
		}
		p.storeMu.RLock()
		kv, ok := p.store[entry.Key]
		p.storeMu.RUnlock()

		msg := ReadMessage{TxnID: spec.id, Key: entry.Key, FromPartition: pid}
		if ok {
			msg.Value = append([]byte(nil), kv.value...)
			msg.Version = kv.version
		}
		for _, target := range rt.partitions {
			if target == pid {
				// 本地参与方直接聚合，绕过网络以减少自投递噪声。
				r.deliver(rt, msg)
				continue
			}
			r.net.Send(target, msg)
		}
	}
	return nil
}

// reconCheck 复核侦察读键的当前版本与侦察版本是否一致。
// 返回 (中止原因, 是否中止)；版本不一致在所有副本上同样发生，结论确定。
func (r *Replica) reconCheck(rt *txnRuntime) (string, bool) {
	rt.collectedMu.Lock()
	defer rt.collectedMu.Unlock()
	for _, entry := range rt.spec.reads {
		cur, ok := rt.collected[entry.Key]
		if !ok {
			return fmt.Sprintf("recon read of key %q missing at execution", entry.Key), true
		}
		if cur.Version != entry.ReconVersion {
			return fmt.Sprintf(
				"recon version conflict on key %q: observed %d at reconnaissance, current %d",
				entry.Key, entry.ReconVersion, cur.Version,
			), true
		}
	}
	return "", false
}

// sortedReads 返回按键升序的读结果以及不存在键列表。
func (r *Replica) sortedReads(rt *txnRuntime) ([]KV, []string) {
	rt.collectedMu.Lock()
	reads := make([]KV, 0, len(rt.collected))
	for _, kv := range rt.collected {
		reads = append(reads, kv)
	}
	rt.collectedMu.Unlock()

	sort.Slice(reads, func(i, j int) bool { return reads[i].Key < reads[j].Key })
	var absent []string
	for _, kv := range reads {
		if kv.Version == 0 {
			absent = append(absent, kv.Key)
		}
	}
	return reads, absent
}

// applyWrites 执行确定性过程产出的写集，仅允许写入声明并加锁的键。
func (r *Replica) applyWrites(rt *txnRuntime, writes map[string][]byte) error {
	allowed := make(map[string]struct{}, len(rt.spec.writes))
	for _, key := range rt.spec.writes {
		allowed[key] = struct{}{}
	}
	keys := make([]string, 0, len(writes))
	for key := range writes {
		if _, ok := allowed[key]; !ok {
			return fmt.Errorf("calvin: transaction %s wrote undeclared key %q", rt.spec.id, key)
		}
		keys = append(keys, key)
	}
	sort.Strings(keys)

	applied := make(map[string][]byte, len(keys))
	for _, key := range keys {
		pid := r.PartitionOf(key)
		p := r.partitions[pid]
		value := append([]byte(nil), writes[key]...)
		p.storeMu.Lock()
		entry := p.store[key]
		entry.version++
		entry.value = value
		p.store[key] = entry
		p.storeMu.Unlock()
		applied[key] = value
	}
	rt.result.AppliedWrites = writes
	return nil
}

// readContains 判断读条目切片是否包含某键。
func readContains(entries []ReadEntry, key string) (ReadEntry, bool) {
	for _, entry := range entries {
		if entry.Key == key {
			return entry, true
		}
	}
	return ReadEntry{}, false
}
