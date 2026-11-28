package rediscluster

import "strings"

// HashSlots is the fixed number of Redis Cluster hash slots.
const HashSlots = 16384

// crc16Table holds the CCITT CRC-16 lookup table for polynomial 0x1021.
var crc16Table [256]uint16

func init() {
	for i := 0; i < 256; i++ {
		crc := uint16(i) << 8
		for bit := 0; bit < 8; bit++ {
			if crc&0x8000 != 0 {
				crc = (crc << 1) ^ 0x1021
			} else {
				crc <<= 1
			}
		}
		crc16Table[i] = crc
	}
}

// CRC16 computes the CCITT CRC-16 checksum of data: polynomial 0x1021,
// initial value zero, no reflection and no final XOR. This is the variant
// Redis Cluster uses to place keys on hash slots.
func CRC16(data []byte) uint16 {
	var crc uint16
	for _, b := range data {
		crc = (crc << 8) ^ crc16Table[byte(crc>>8)^b]
	}
	return crc
}

// HashTag extracts the hash tag of key following the Redis Cluster spec.
//
// The tag is the non-empty substring between the first '{' and the first '}'
// that follows it. If there is no closing brace, or the braces are empty
// ("{}"), the whole key is hashed instead. Only the first pair of braces is
// considered, so additional braces are part of the tag, e.g. the tag of
// "foo{{bar}}" is "{bar".
func HashTag(key string) string {
	start := strings.IndexByte(key, '{')
	if start < 0 {
		return key
	}
	rest := key[start+1:]
	end := strings.IndexByte(rest, '}')
	if end <= 0 {
		return key
	}
	return rest[:end]
}

// Slot returns the hash slot (0..16383) that key belongs to.
func Slot(key string) int {
	return int(CRC16([]byte(HashTag(key))) % HashSlots)
}
