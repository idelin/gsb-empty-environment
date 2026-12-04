package calvin

import (
	"bytes"
	"encoding/binary"
	"sort"
)

// CanonicalState 导出整个副本的确定性规范字节表示，用于跨副本比特一致性比对。
//
// 编码顺序固定：按分区编号、分区内按键升序，依次写入键长度、键、版本、
// 值长度、值。所有整数使用大端序，因此只要逻辑状态相同，输出字节完全
// 相同，与 goroutine 调度和网络消息到达时机无关。
func (r *Replica) CanonicalState() []byte {
	var buf bytes.Buffer
	var u64 [8]byte

	writeBytes := func(b []byte) {
		binary.BigEndian.PutUint64(u64[:], uint64(len(b)))
		buf.Write(u64[:])
		buf.Write(b)
	}

	binary.BigEndian.PutUint64(u64[:], uint64(r.numPartitions))
	buf.Write(u64[:])

	for pid, p := range r.partitions {
		binary.BigEndian.PutUint64(u64[:], uint64(pid))
		buf.Write(u64[:])

		p.storeMu.RLock()
		keys := make([]string, 0, len(p.store))
		for key := range p.store {
			keys = append(keys, key)
		}
		sort.Strings(keys)
		binary.BigEndian.PutUint64(u64[:], uint64(len(keys)))
		buf.Write(u64[:])
		for _, key := range keys {
			entry := p.store[key]
			writeBytes([]byte(key))
			binary.BigEndian.PutUint64(u64[:], entry.version)
			buf.Write(u64[:])
			writeBytes(entry.value)
		}
		p.storeMu.RUnlock()
	}
	return buf.Bytes()
}
