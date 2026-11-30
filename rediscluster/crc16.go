package rediscluster

// crc16Table is the XMODEM CRC16 lookup table (polynomial 0x1021) used by
// Redis Cluster. It is generated once at package initialization.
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

// CRC16 computes the XMODEM CRC16 checksum of data: polynomial 0x1021,
// initial value 0, no reflection and no final XOR. This is exactly the
// variant mandated by the Redis Cluster specification.
func CRC16(data []byte) uint16 {
	var crc uint16
	for _, b := range data {
		crc = (crc << 8) ^ crc16Table[byte(crc>>8)^b]
	}
	return crc
}
