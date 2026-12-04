package calvin

import (
	"context"
	"fmt"
	"sort"
	"sync"
)

// RunBatch 按全局全序执行一个事务批次，返回与 items 一一对应的执行结果。
//
// 执行阶段：
//  1. 侦察事务在批次起始快照上展开为确定的读写集；
//  2. 各分区按全局顺序一次性顺序入队全部 S/X 锁请求；
//  3. 每个事务的参与分区获取锁后做本地读并广播读结果；
//  4. 各参与分区收齐全部读结果后运行同一确定性过程并写入、释放锁；
//  5. 侦察事务在锁内复核版本，失败则确定性中止，交由调用方重定序。
func (r *Replica) RunBatch(ctx context.Context, items []BatchItem) ([]TxnResult, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}

	// 事务 ID 在一个批次内必须唯一：锁队列与消息聚合都以 ID 为键。
	seenID := make(map[string]struct{}, len(items))
	for _, item := range items {
		var id string
		switch t := item.(type) {
		case TxnSpec:
			id = t.ID
		case *TxnSpec:
			id = t.ID
		case ReconSpec:
			id = t.ID
		case *ReconSpec:
			id = t.ID
		default:
			return nil, fmt.Errorf("calvin: unsupported BatchItem type %T", item)
		}
		if _, dup := seenID[id]; dup {
			return nil, fmt.Errorf("calvin: duplicate transaction id %q in batch", id)
		}
		seenID[id] = struct{}{}
	}

	snapshot := r.batchSnapshot()

	// 阶段一：预处理，侦察事务在快照上展开为普通读写集。
	specs := make([]*effectiveSpec, len(items))
	for i, item := range items {
		spec, err := r.buildSpec(ctx, item, snapshot)
		if err != nil {
			return nil, fmt.Errorf("calvin: batch item %d preparation failed: %w", i, err)
		}
		specs[i] = spec
	}

	runtimes := make([]*txnRuntime, len(specs))
	for i, spec := range specs {
		rt := &txnRuntime{
			spec:       spec,
			readOwners: make(map[string]int),
			collected:  make(map[string]KV),
			readyCh:    make(chan struct{}),
		}
		partSet := make(map[int]struct{})
		for _, entry := range spec.reads {
			owner := r.PartitionOf(entry.Key)
			rt.readOwners[entry.Key] = owner
			partSet[owner] = struct{}{}
		}
		for _, key := range spec.writes {
			partSet[r.PartitionOf(key)] = struct{}{}
		}
		for pid := range partSet {
			rt.partitions = append(rt.partitions, pid)
		}
		sort.Ints(rt.partitions)
		rt.expected = len(spec.reads)
		if rt.expected == 0 {
			rt.readyOnce.Do(func() { close(rt.readyCh) })
		}
		runtimes[i] = rt
	}

	// 阶段二：各分区严格按全局顺序一次性入队全部锁请求。
	// 所有分区的入队必须先于 worker 启动完成，入队顺序即定序层全序。
	for idx, spec := range specs {
		if spec.reconAbort {
			continue
		}
		writeSet := make(map[string]struct{}, len(spec.writes))
		for _, key := range spec.writes {
			writeSet[key] = struct{}{}
		}
		seen := make(map[string]struct{})
		// 读集键：写集中的同名键升级为 X，否则申请 S。
		for _, entry := range spec.reads {
			mode := ModeShared
			if _, isWrite := writeSet[entry.Key]; isWrite {
				mode = ModeExclusive
			}
			pid := runtimes[idx].readOwners[entry.Key]
			r.partitions[pid].locks.Enqueue(spec.id, entry.Key, mode)
			seen[entry.Key] = struct{}{}
		}
		// 仅写不读的键：申请 X。
		for _, key := range spec.writes {
			if _, ok := seen[key]; ok {
				continue
			}
			pid := r.PartitionOf(key)
			r.partitions[pid].locks.Enqueue(spec.id, key, ModeExclusive)
		}
	}

	// 阶段三：分区消息泵，把乱序到达的网络读消息分发到事务聚合器。
	pumpStop := r.startPumps(runtimes)

	// 阶段四：每个事务一个 worker，在各参与分区按序获锁、读广播、执行、释放。
	var wg sync.WaitGroup
	for idx := range runtimes {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			r.executeTxn(ctx, runtimes[i])
		}(idx)
	}
	wg.Wait()
	close(pumpStop)

	results := make([]TxnResult, len(runtimes))
	for i, rt := range runtimes {
		results[i] = rt.result
	}
	return results, nil
}

// buildSpec 把批次条目预处理为内部执行规格；侦察事务在此阶段运行侦察逻辑。
func (r *Replica) buildSpec(ctx context.Context, item BatchItem, snapshot map[string]kvEntry) (*effectiveSpec, error) {
	switch t := item.(type) {
	case TxnSpec:
		return buildPlainSpec(t), nil
	case *TxnSpec:
		return buildPlainSpec(*t), nil
	case ReconSpec:
		return r.buildReconSpec(ctx, t, snapshot)
	case *ReconSpec:
		return r.buildReconSpec(ctx, *t, snapshot)
	default:
		return nil, fmt.Errorf("calvin: unsupported BatchItem type %T", item)
	}
}

// buildPlainSpec 对普通事务的读写集排序、去重并确定锁模式。
func buildPlainSpec(t TxnSpec) *effectiveSpec {
	writeSet := make(map[string]struct{}, len(t.WriteSet))
	for _, key := range t.WriteSet {
		writeSet[key] = struct{}{}
	}
	readSet := make(map[string]struct{}, len(t.ReadSet))
	for _, key := range t.ReadSet {
		readSet[key] = struct{}{}
	}

	reads := make([]ReadEntry, 0, len(readSet))
	for key := range readSet {
		reads = append(reads, ReadEntry{Key: key})
	}
	sortReadEntries(reads)

	writes := make([]string, 0, len(writeSet))
	for key := range writeSet {
		writes = append(writes, key)
	}
	sort.Strings(writes)

	return &effectiveSpec{
		id:        t.ID,
		reads:     reads,
		writes:    writes,
		procedure: t.Procedure,
	}
}

// buildReconSpec 在批次起始快照上运行侦察函数，记录动态读写集与观察版本。
func (r *Replica) buildReconSpec(ctx context.Context, t ReconSpec, snapshot map[string]kvEntry) (*effectiveSpec, error) {
	reader := newReconReader(snapshot)
	writes, err := t.Recon(ctx, reader)
	if err != nil {
		return nil, fmt.Errorf("recon phase of %s: %w", t.ID, err)
	}
	touched := reader.touchedEntries()

	writeSet := make(map[string]struct{}, len(writes))
	writeValues := make(map[string][]byte, len(writes))
	for key, value := range writes {
		writeSet[key] = struct{}{}
		writeValues[key] = append([]byte(nil), value...)
	}

	// 侦察读到的键都进入读集；同时被写的键在执行期升级为 X 锁。
	readSet := make(map[string]ReadEntry, len(touched))
	for _, entry := range touched {
		readSet[entry.Key] = entry
	}
	reads := make([]ReadEntry, 0, len(readSet))
	for _, entry := range readSet {
		reads = append(reads, entry)
	}
	sortReadEntries(reads)

	writeKeys := make([]string, 0, len(writeSet))
	for key := range writeSet {
		writeKeys = append(writeKeys, key)
	}
	sort.Strings(writeKeys)

	return &effectiveSpec{
		id:          t.ID,
		reads:       reads,
		writes:      writeKeys,
		writeValues: writeValues,
		procedure:   t.Procedure,
		isRecon:     true,
	}, nil
}

// sortReadEntries 按键升序排序读条目。
func sortReadEntries(entries []ReadEntry) {
	sort.Slice(entries, func(i, j int) bool { return entries[i].Key < entries[j].Key })
}
