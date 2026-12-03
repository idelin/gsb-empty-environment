package snapshotcoord

import (
	"crypto/rand"
	"encoding/hex"
)

// newUID creates a compact random Kubernetes-style identifier without external dependencies.
func newUID(prefix string) string {
	bytes := make([]byte, 16)
	if _, err := rand.Read(bytes); err != nil {
		return prefix + "-" + "00000000000000000000000000000000"
	}
	return prefix + "-" + hex.EncodeToString(bytes)
}
