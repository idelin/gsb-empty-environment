package configcenter

import (
	"hash/fnv"
	"strings"
)

// BucketModulus 是百分比灰度桶空间（10000 个基点）。
const BucketModulus = uint64(10000)

// CanaryBucket 按规范公式计算确定性桶号：
//
//	FNV-1a-64(app + instanceID + salt) % 10000
//
// 输入拼接不加分隔符，与任务定义严格一致；相同输入永远得到相同桶号，
// 因此同一实例在规则/权重不变时分流结果稳定。
func CanaryBucket(app, instanceID, salt string) uint64 {
	h := fnv.New64a()
	_, _ = h.Write([]byte(app + instanceID + salt))
	return h.Sum64() % BucketModulus
}

// InPercent 判断桶号是否落入 [0, weight) 区间。weight 范围 0..10000：
// weight<=0 永不命中，weight>=10000 全量命中。
func InPercent(app, instanceID, salt string, weight int) bool {
	if weight <= 0 {
		return false
	}
	if weight >= int(BucketModulus) {
		return true
	}
	return CanaryBucket(app, instanceID, salt) < uint64(weight)
}

func containsString(set []string, target string) bool {
	for _, item := range set {
		if item == target {
			return true
		}
	}
	return false
}

func splitComma(value string) []string {
	parts := strings.Split(value, ",")
	out := make([]string, 0, len(parts))
	for _, part := range parts {
		part = strings.TrimSpace(part)
		if part != "" {
			out = append(out, part)
		}
	}
	return out
}

func hasPrefix(s, prefix string) bool { return strings.HasPrefix(s, prefix) }
func hasSuffix(s, suffix string) bool { return strings.HasSuffix(s, suffix) }
func containsSubstring(s, substr string) bool {
	return substr != "" && strings.Contains(s, substr)
}
