package prefixlb

import (
	"encoding/binary"
	"hash/fnv"
	"sort"
)

// ringEntry 是一致性哈希环上的一个虚拟节点。
type ringEntry struct {
	hash      uint64
	replicaID string
}

// hashRing 是带虚拟节点的一致性哈希环，仅服务于回退路由。
type hashRing struct {
	virtualNodes int
	entries      []ringEntry
}

func newHashRing(virtualNodes int) *hashRing {
	if virtualNodes <= 0 {
		virtualNodes = 64
	}
	return &hashRing{virtualNodes: virtualNodes}
}

// ringKey 生成副本虚拟节点的哈希键。
// 先写入 4 字节小端序号再写入副本 ID，打散短字符串在 FNV-1a 下的聚集。
func ringKey(replicaID string, index int) uint64 {
	var buf [4]byte
	binary.LittleEndian.PutUint32(buf[:], uint32(index))
	return hashUniform(append(buf[:], []byte(replicaID)...))
}

// hashUniform 对任意字节序列做均匀化哈希：FNV-1a 后接 SplitMix64 风格
// 的常数混淆，弥补 FNV 雪崩不足导致的环上弧段不均。
func hashUniform(data []byte) uint64 {
	h := fnv.New64a()
	h.Write(data)
	return mix64(h.Sum64())
}

// mix64 是 SplitMix64 的最终化混淆函数。
func mix64(z uint64) uint64 {
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9
	z = (z ^ (z >> 27)) * 0x94d049bb133111eb
	return z ^ (z >> 31)
}

// rebuild 依据当前健康且未摘除的副本集合重建环。
func (r *hashRing) rebuild(replicaIDs []string) {
	entries := make([]ringEntry, 0, len(replicaIDs)*r.virtualNodes)
	for _, id := range replicaIDs {
		for i := 0; i < r.virtualNodes; i++ {
			entries = append(entries, ringEntry{hash: ringKey(id, i), replicaID: id})
		}
	}
	sort.Slice(entries, func(i, j int) bool {
		if entries[i].hash != entries[j].hash {
			return entries[i].hash < entries[j].hash
		}
		return entries[i].replicaID < entries[j].replicaID
	})
	r.entries = entries
}

// Get 返回 key 在环上顺时针命中的副本；空环返回空字符串。
func (r *hashRing) Get(key string) string {
	if len(r.entries) == 0 || key == "" {
		return ""
	}
	target := hashUniform([]byte(key))

	idx := sort.Search(len(r.entries), func(i int) bool {
		return r.entries[i].hash >= target
	})
	if idx == len(r.entries) {
		idx = 0
	}
	return r.entries[idx].replicaID
}

// Size 返回环上虚拟节点数量。
func (r *hashRing) Size() int {
	return len(r.entries)
}

// remapRatio 计算副本集合从 old 变为 new 时，给定一组 key 的重映射比例，
// 用于评估扩缩容对亲和性的扰动。
func remapRatio(oldIDs, newIDs []string, virtualNodes int, keys []string) float64 {
	if len(keys) == 0 {
		return 0
	}
	oldRing := newHashRing(virtualNodes)
	oldRing.rebuild(oldIDs)
	newRing := newHashRing(virtualNodes)
	newRing.rebuild(newIDs)

	changed := 0
	for _, key := range keys {
		if oldRing.Get(key) != newRing.Get(key) {
			changed++
		}
	}
	return float64(changed) / float64(len(keys))
}
