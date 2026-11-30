package main

import "encoding/hex"

func vexlinkDecodeHex(value string) ([]byte, error) {
	return hex.DecodeString(value)
}
