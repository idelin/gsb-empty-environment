package qpack

import "strconv"

func u64(v uint64) string { return strconv.FormatUint(v, 10) }

func addOK(a, b uint64) (uint64, bool) {
	if a > ^uint64(0)-b {
		return 0, false
	}
	return a + b, true
}
