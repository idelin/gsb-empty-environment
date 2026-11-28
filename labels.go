package tsdb

import (
	"sort"
	"strings"
)

// Label is a single name/value pair.
type Label struct {
	Name  string
	Value string
}

// Labels is a set of labels identifying a series, sorted by name.
type Labels []Label

// NewLabels builds sorted Labels from a map.
func NewLabels(m map[string]string) Labels {
	ls := make(Labels, 0, len(m))
	for n, v := range m {
		ls = append(ls, Label{Name: n, Value: v})
	}
	sort.Slice(ls, func(i, j int) bool { return ls[i].Name < ls[j].Name })
	return ls
}

// Hash returns a stable FNV-1a hash of the label set, used as the
// series reference.
func (l Labels) Hash() uint64 {
	const (
		offset64 = 14695981039346656037
		prime64  = 1099511628211
	)
	h := uint64(offset64)
	for _, lbl := range l {
		for i := 0; i < len(lbl.Name); i++ {
			h ^= uint64(lbl.Name[i])
			h *= prime64
		}
		h ^= 0xff
		h *= prime64
		for i := 0; i < len(lbl.Value); i++ {
			h ^= uint64(lbl.Value[i])
			h *= prime64
		}
		h ^= 0xfe
		h *= prime64
	}
	return h
}

// Get returns the value of the label with the given name.
func (l Labels) Get(name string) (string, bool) {
	for _, lbl := range l {
		if lbl.Name == name {
			return lbl.Value, true
		}
	}
	return "", false
}

func (l Labels) String() string {
	var sb strings.Builder
	sb.WriteByte('{')
	for i, lbl := range l {
		if i > 0 {
			sb.WriteString(", ")
		}
		sb.WriteString(lbl.Name)
		sb.WriteString("=\"")
		sb.WriteString(lbl.Value)
		sb.WriteByte('"')
	}
	sb.WriteByte('}')
	return sb.String()
}
