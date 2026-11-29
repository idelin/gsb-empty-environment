package cilium

import (
	"errors"
	"fmt"
	"net"
	"sort"
	"sync"
)

var ErrInvalidIP = errors.New("cilium: invalid IP address")

type trieNode struct {
	child    [2]*trieNode
	hasValue bool
	value    Identity
}

// IPCacheEntry is one prefix-to-identity mapping.
type IPCacheEntry struct {
	Prefix   string
	Identity Identity
}

type cacheEntry struct {
	prefix   *net.IPNet
	identity Identity
}

// IPCache is an IPv4/IPv6 longest-prefix-match table. Identities inserted at a
// more specific prefix always win over parent prefixes.
type IPCache struct {
	mu      sync.RWMutex
	v4      *trieNode
	v6      *trieNode
	entries map[string]cacheEntry
}

// NewIPCache returns an empty cache.
func NewIPCache() *IPCache {
	return &IPCache{
		v4:      &trieNode{},
		v6:      &trieNode{},
		entries: make(map[string]cacheEntry),
	}
}

// Insert adds a prefix mapping. Inserting the same prefix twice replaces its
// identity.
func (cache *IPCache) Insert(prefix *net.IPNet, identity Identity) error {
	if cache == nil {
		return errors.New("cilium: nil IPCache")
	}
	if prefix == nil {
		return ErrInvalidCIDR
	}
	if identity > MaxIdentity {
		return fmt.Errorf("cilium: identity %d exceeds 24 bits", identity)
	}

	prefix = canonicalPrefix(prefix)
	if prefix == nil {
		return ErrInvalidCIDR
	}
	ones, bits := prefix.Mask.Size()
	if ones < 0 {
		return ErrInvalidCIDR
	}
	key := cacheKey(prefix)

	cache.mu.Lock()
	defer cache.mu.Unlock()
	cache.entries[key] = cacheEntry{prefix: prefix, identity: identity}

	if bits == 32 {
		insertTrie(cache.v4, prefix.IP.To4(), ones, identity)
		return nil
	}
	insertTrie(cache.v6, prefix.IP.To16(), ones, identity)
	return nil
}

// InsertCIDR parses and inserts a CIDR mapping.
func (cache *IPCache) InsertCIDR(cidr string, identity Identity) error {
	prefix, err := ParseCIDR(cidr)
	if err != nil {
		return err
	}
	return cache.Insert(prefix, identity)
}

// InsertIP inserts a host prefix for ip.
func (cache *IPCache) InsertIP(ip net.IP, identity Identity) error {
	prefix, err := hostPrefix(ip)
	if err != nil {
		return err
	}
	return cache.Insert(prefix, identity)
}

// Lookup returns the identity with the longest prefix containing ip.
func (cache *IPCache) Lookup(ip net.IP) (Identity, bool) {
	if cache == nil || ip == nil {
		return IdentityAny, false
	}
	cache.mu.RLock()
	defer cache.mu.RUnlock()

	if ip4 := ip.To4(); ip4 != nil {
		return lookupTrie(cache.v4, ip4, 32)
	}
	ip16 := ip.To16()
	if ip16 == nil {
		return IdentityAny, false
	}
	return lookupTrie(cache.v6, ip16, 128)
}

// LookupOrDefault returns def when no prefix matches.
func (cache *IPCache) LookupOrDefault(ip net.IP, def Identity) Identity {
	if identity, ok := cache.Lookup(ip); ok {
		return identity
	}
	return def
}

// LookupString resolves a textual IP.
func (cache *IPCache) LookupString(address string) (Identity, bool) {
	ip := net.ParseIP(address)
	if ip == nil {
		return IdentityAny, false
	}
	return cache.Lookup(ip)
}

// Delete removes a prefix. It returns true when the prefix existed.
func (cache *IPCache) Delete(prefix *net.IPNet) bool {
	if cache == nil || prefix == nil {
		return false
	}
	key := cacheKey(canonicalPrefix(prefix))
	cache.mu.Lock()
	defer cache.mu.Unlock()
	if _, ok := cache.entries[key]; !ok {
		return false
	}
	delete(cache.entries, key)
	cache.rebuildLocked()
	return true
}

// Len returns the number of distinct prefixes in the cache.
func (cache *IPCache) Len() int {
	if cache == nil {
		return 0
	}
	cache.mu.RLock()
	defer cache.mu.RUnlock()
	return len(cache.entries)
}

// Entries returns every prefix mapping in canonical order.
func (cache *IPCache) Entries() []IPCacheEntry {
	if cache == nil {
		return nil
	}
	cache.mu.RLock()
	defer cache.mu.RUnlock()
	out := make([]IPCacheEntry, 0, len(cache.entries))
	for _, entry := range cache.entries {
		out = append(out, IPCacheEntry{Prefix: entry.prefix.String(), Identity: entry.identity})
	}
	sort.Slice(out, func(i, j int) bool {
		return out[i].Prefix < out[j].Prefix
	})
	return out
}

// Clone returns an independent copy of the cache.
func (cache *IPCache) Clone() *IPCache {
	if cache == nil {
		return NewIPCache()
	}
	cache.mu.RLock()
	entries := make([]cacheEntry, 0, len(cache.entries))
	for _, entry := range cache.entries {
		entries = append(entries, entry)
	}
	cache.mu.RUnlock()

	clone := NewIPCache()
	for _, entry := range entries {
		_ = clone.Insert(entry.prefix, entry.identity)
	}
	return clone
}

func (cache *IPCache) rebuildLocked() {
	cache.v4 = &trieNode{}
	cache.v6 = &trieNode{}
	for _, entry := range cache.entries {
		ones, bits := entry.prefix.Mask.Size()
		if bits == 32 {
			insertTrie(cache.v4, entry.prefix.IP.To4(), ones, entry.identity)
		} else {
			insertTrie(cache.v6, entry.prefix.IP.To16(), ones, entry.identity)
		}
	}
}

func insertTrie(root *trieNode, ip net.IP, ones int, identity Identity) {
	node := root
	for bit := 0; bit < ones; bit++ {
		index := (ip[bit/8] >> uint(7-bit%8)) & 1
		if node.child[index] == nil {
			node.child[index] = &trieNode{}
		}
		node = node.child[index]
	}
	node.value = identity
	node.hasValue = true
}

func lookupTrie(root *trieNode, ip net.IP, bits int) (Identity, bool) {
	node := root
	if node == nil {
		return IdentityAny, false
	}
	value := IdentityAny
	found := false
	if node.hasValue {
		value = node.value
		found = true
	}
	for bit := 0; bit < bits; bit++ {
		index := (ip[bit/8] >> uint(7-bit%8)) & 1
		node = node.child[index]
		if node == nil {
			break
		}
		if node.hasValue {
			value = node.value
			found = true
		}
	}
	return value, found
}

func hostPrefix(ip net.IP) (*net.IPNet, error) {
	if ip4 := ip.To4(); ip4 != nil {
		return &net.IPNet{IP: ip4, Mask: net.CIDRMask(32, 32)}, nil
	}
	ip16 := ip.To16()
	if ip16 == nil {
		return nil, ErrInvalidIP
	}
	return &net.IPNet{IP: ip16, Mask: net.CIDRMask(128, 128)}, nil
}

func cacheKey(prefix *net.IPNet) string {
	ones, bits := prefix.Mask.Size()
	return fmt.Sprintf("%d:%s/%d", bits, prefix.IP.String(), ones)
}
