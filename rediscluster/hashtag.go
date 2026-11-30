package rediscluster

// SlotCount is the fixed number of Redis Cluster hash slots.
const SlotCount = 16384

// AllSlots returns every valid hash slot in ascending order. It is handy when
// assigning the whole key space to a single node during cluster bootstrap.
func AllSlots() []int {
	slots := make([]int, SlotCount)
	for i := range slots {
		slots[i] = i
	}
	return slots
}

// HashSlot returns the Redis Cluster hash slot (0..16383) that key maps to.
func HashSlot(key string) int {
	return int(CRC16([]byte(hashTag(key))) & 0x3fff)
}

// HashTag returns the effective hash-tag substring of key: the contents of the
// first valid "{...}" pair, or the whole key when no valid tag exists.
func HashTag(key string) string {
	return hashTag(key)
}

// hashTag implements the Redis Cluster hash-tag extraction rule. Only the
// first '{' and the first '}' after it are considered, and the pair is valid
// only when at least one character sits between the braces. An empty "{}"
// pair is ignored and the full key is hashed instead.
func hashTag(key string) string {
	open := -1
	for i := 0; i < len(key); i++ {
		switch key[i] {
		case '{':
			if open == -1 {
				open = i
			}
		case '}':
			if open != -1 {
				if i > open+1 {
					return key[open+1 : i]
				}
				return key
			}
		}
	}
	return key
}

// checkSameSlot validates that every key hashes to the same slot and returns
// that slot. Cross-slot key sets are rejected with ErrCrossSlot.
func checkSameSlot(keys []string) (int, error) {
	slot := HashSlot(keys[0])
	for _, key := range keys[1:] {
		if HashSlot(key) != slot {
			return 0, ErrCrossSlot
		}
	}
	return slot, nil
}
