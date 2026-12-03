package main

import (
	"encoding/json"
	"fmt"
	"os"
	"sort"
)

func rotl32(x uint32, r uint) uint32 { return (x << r) | (x >> (32 - r)) }

// MurmurHash3 x86 32-bit, canonical reference translation (independent of the TS port).
func murmur3x86_32(data []byte, seed uint32) uint32 {
	const c1 = 0xcc9e2d51
	const c2 = 0x1b873593
	nblocks := len(data) / 4
	h1 := seed
	for i := 0; i < nblocks; i++ {
		k1 := uint32(data[i*4]) | uint32(data[i*4+1])<<8 | uint32(data[i*4+2])<<16 | uint32(data[i*4+3])<<24
		k1 *= c1
		k1 = rotl32(k1, 15)
		k1 *= c2
		h1 ^= k1
		h1 = rotl32(h1, 13)
		h1 = h1*5 + 0xe6546b64
	}
	tail := data[nblocks*4:]
	var k1 uint32
	switch len(tail) {
	case 3:
		k1 ^= uint32(tail[2]) << 16
		fallthrough
	case 2:
		k1 ^= uint32(tail[1]) << 8
		fallthrough
	case 1:
		k1 ^= uint32(tail[0])
		k1 *= c1
		k1 = rotl32(k1, 15)
		k1 *= c2
		h1 ^= k1
	}
	h1 ^= uint32(len(data))
	h1 ^= h1 >> 16
	h1 *= 0x85ebca6b
	h1 ^= h1 >> 13
	h1 *= 0xc2b2ae35
	h1 ^= h1 >> 16
	return h1
}

type Bucket struct {
	Variant string `json:"variant"`
	Weight  int64  `json:"weight"`
}

type Case struct {
	Key         string   `json:"key"`
	Seed        uint32   `json:"seed"`
	Hash        uint32   `json:"hash"`
	HashHex     string   `json:"hashHex"`
	Mod100      uint32   `json:"mod100"`
	Pct         float64  `json:"pct"`
	Weights     []Bucket `json:"weights"`
	RatioPick   string   `json:"ratioPick"`
	RatioIndex  int      `json:"ratioIndex"`
	ClassicPick string   `json:"classicPick"`
	ClassicIndex int     `json:"classicIndex"`
}

func ratioPick(h uint32, bs []Bucket) (int, string) {
	var total, cum int64
	for _, b := range bs {
		total += b.Weight
	}
	for i, b := range bs {
		cum += b.Weight
		// h * total < cum * 2^32  (exact, uint64 safe for these weights)
		if uint64(h)*uint64(total) < uint64(cum)<<32 {
			return i, b.Variant
		}
	}
	return len(bs) - 1, bs[len(bs)-1].Variant
}

func classicPick(h uint32, bs []Bucket) (int, string) {
	bucket := h % 100
	var total, cum int64
	for _, b := range bs {
		total += b.Weight
	}
	for i, b := range bs {
		cum += b.Weight
		threshold := uint32(cum*100/total)
		if bucket < threshold {
			return i, b.Variant
		}
	}
	return len(bs) - 1, bs[len(bs)-1].Variant
}

func main() {
	keys := []string{"", "0", "hello", "foo", "user-1", "user-2", "user-12345", "alice", "bob",
		"tenant-acme:u42", "flagX:user-7", "你好世界", "🎉🚀", "client-9f8e7d6c", "1234567890"}
	configs := [][]Bucket{
		{{"red", 50}, {"green", 50}},
		{{"A", 10}, {"B", 20}, {"C", 70}},
		{{"a", 1}, {"b", 2}, {"c", 3}},
		{{"v0", 25}, {"v1", 25}, {"v2", 25}, {"v3", 25}},
		{{"canary", 5}, {"stable", 95}},
		{{"one", 1}, {"ninety-nine", 99}},
		{{"off", 0}, {"on", 100}},
	}
	var cases []Case
	for ci, cfg := range configs {
		for ki, key := range keys {
			seed := uint32(0)
			if ci == 0 && ki == 2 {
				seed = 0x9747b28c // seed-vector cross-check case (key hello)
			}
			h := murmur3x86_32([]byte(key), seed)
			ri, rp := ratioPick(h, cfg)
			cix, cp := classicPick(h, cfg)
			c := Case{Key: key, Seed: seed, Hash: h, HashHex: fmt.Sprintf("0x%08x", h),
				Mod100: h % 100, Pct: float64(h) / 4294967296.0 * 100,
				Weights: cfg, RatioPick: rp, RatioIndex: ri, ClassicPick: cp, ClassicIndex: cix}
			cases = append(cases, c)
		}
	}
	// hash-only standard vectors (seed 0), broad string table incl. lengths 0..24 of 'a'
	type HVec struct {
		Input string `json:"input"`
		Seed  uint32 `json:"seed"`
		Hex   string `json:"hex"`
		Dec   uint32 `json:"dec"`
	}
	var hvecs []HVec
	hashInputs := []string{"", "0", "1", "2", "3", "a", "b", "c", "foo", "bar", "baz", "hello",
		"Hello, World!", "targetingKey", "user-12345", "tenant-acme", "v1.2.3",
		"1.2.3-beta.1+build.42", "café", "naïve", "你好世界", "🎉🚀"}
	for _, s := range hashInputs {
		h := murmur3x86_32([]byte(s), 0)
		hvecs = append(hvecs, HVec{s, 0, fmt.Sprintf("0x%08x", h), h})
	}
	for n := 1; n <= 24; n++ {
		s := string(make([]byte, n))
		b := make([]byte, n)
		for i := range b {
			b[i] = 'a'
		}
		h := murmur3x86_32(b, 0)
		hvecs = append(hvecs, HVec{string(b), 0, fmt.Sprintf("0x%08x", h), h})
		_ = s
	}
	h2 := murmur3x86_32([]byte("hello"), 0x9747b28c)
	hvecs = append(hvecs, HVec{"hello", 0x9747b28c, fmt.Sprintf("0x%08x", h2), h2})
	h0 := murmur3x86_32(nil, 0x9747b28c)
	hvecs = append(hvecs, HVec{"", 0x9747b28c, fmt.Sprintf("0x%08x", h0), h0})
	sort.Slice(hvecs, func(i, j int) bool { return hvecs[i].Hex < hvecs[j].Hex })

	out := map[string]any{"hashVectors": hvecs, "fractionalCases": cases}
	jb, _ := json.MarshalIndent(out, "", "  ")
	target := os.Args[1]
	if err := os.WriteFile(target, jb, 0o644); err != nil {
		panic(err)
	}
	fmt.Println("wrote", target, "cases:", len(cases), "hashvecs:", len(hvecs))
}
