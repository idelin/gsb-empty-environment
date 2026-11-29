package cluster

import "strings"

// NumSlots is the size of the Redis Cluster hash slot space.
const NumSlots = 16384

// HashTag extracts the substring used for hashing a key.
//
// Redis hash tag rules: only the first '{' and the first '}' that follows
// it are considered. The tag applies only when it is non-empty; otherwise
// the whole key is hashed. Examples:
//
//	"{user1000}.following" -> "user1000"
//	"a{b}c{d}"             -> "b"     (only the first pair matters)
//	"foo{}{bar}"           -> "foo{}{bar}" (empty first tag is ignored)
//	"foo{bar"              -> "foo{bar"    (no closing brace)
//	"plain"                -> "plain"
func HashTag(key string) string {
	open := strings.IndexByte(key, '{')
	if open < 0 {
		return key
	}
	rest := key[open+1:]
	closing := strings.IndexByte(rest, '}')
	if closing <= 0 { // no '}' after '{', or empty "{}" tag
		return key
	}
	return rest[:closing]
}

// KeySlot maps a key to its hash slot: CRC16(hashtag(key)) % 16384.
func KeySlot(key string) uint16 {
	return CRC16([]byte(HashTag(key))) % NumSlots
}
