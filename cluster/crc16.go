package cluster

// CRC16-CCITT as used by Redis Cluster: polynomial 0x1021 (XModem),
// initial value 0x0000, no input/output reflection, no final XOR.
const crc16Poly = 0x1021

var crc16Table [256]uint16

func init() {
	for i := 0; i < 256; i++ {
		crc := uint16(i) << 8
		for bit := 0; bit < 8; bit++ {
			if crc&0x8000 != 0 {
				crc = (crc << 1) ^ crc16Poly
			} else {
				crc <<= 1
			}
		}
		crc16Table[i] = crc
	}
}

// CRC16 returns the CRC16-CCITT (XModem) checksum of data, identical to
// the crc16() implementation in Redis Cluster.
func CRC16(data []byte) uint16 {
	var crc uint16
	for _, b := range data {
		crc = (crc << 8) ^ crc16Table[byte(crc>>8)^b]
	}
	return crc
}
