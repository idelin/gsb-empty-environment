// Package configcenter 实现可嵌入配置中心服务端的分层配置合成、灰度规则
// 匹配与长轮询通知引擎。仅依赖 Go 标准库。
//
// 合成优先级（严格从低到高）：
//
//	公共 Namespace < 集群默认 < 应用私有 < 命中灰度分支
//
// 高层 Entry 支持显式墓碑（Tombstone）删除标记以屏蔽底层同名键；
// 长轮询仅在客户端最终合成视图的有效 ReleaseID 或内容哈希变化时唤醒。
package configcenter

import (
	"fmt"
	"strconv"
	"strings"
)

// SemVer 是解析后的语义版本：major.minor.patch 加可选预发布标识。
type SemVer struct {
	Major      int
	Minor      int
	Patch      int
	Prerelease []string
	Raw        string
}

// ParseSemVer 解析语义版本字符串。允许前导 v/V 与空白；
// 省略的 minor/patch 按 0 处理。
func ParseSemVer(s string) (SemVer, error) {
	raw := strings.TrimSpace(s)
	raw = strings.TrimPrefix(raw, "v")
	raw = strings.TrimPrefix(raw, "V")
	if raw == "" {
		return SemVer{}, fmt.Errorf("configcenter: 空版本号")
	}
	core := raw
	var prerelease []string
	if i := strings.IndexByte(raw, '-'); i >= 0 {
		core = raw[:i]
		prerelease = strings.Split(raw[i+1:], ".")
		for _, id := range prerelease {
			if id == "" {
				return SemVer{}, fmt.Errorf("configcenter: 非法预发布版本 %q", s)
			}
		}
	}
	parts := strings.Split(core, ".")
	if len(parts) > 3 {
		return SemVer{}, fmt.Errorf("configcenter: 非法版本号 %q", s)
	}
	nums := make([]int, 0, 3)
	for _, part := range parts {
		n, err := strconv.Atoi(part)
		if err != nil || n < 0 {
			return SemVer{}, fmt.Errorf("configcenter: 非法版本号 %q", s)
		}
		nums = append(nums, n)
	}
	for len(nums) < 3 {
		nums = append(nums, 0)
	}
	return SemVer{
		Major:      nums[0],
		Minor:      nums[1],
		Patch:      nums[2],
		Prerelease: prerelease,
		Raw:        s,
	}, nil
}

// Compare 按语义版本 precedence 比较：-1 表示 v < other，0 相等，1 表示 v > other。
func (v SemVer) Compare(other SemVer) int {
	if c := compareInt(v.Major, other.Major); c != 0 {
		return c
	}
	if c := compareInt(v.Minor, other.Minor); c != 0 {
		return c
	}
	if c := compareInt(v.Patch, other.Patch); c != 0 {
		return c
	}
	// 无预发布标识的正式版本优先级高于任何预发布版本。
	switch {
	case len(v.Prerelease) == 0 && len(other.Prerelease) == 0:
		return 0
	case len(v.Prerelease) == 0:
		return 1
	case len(other.Prerelease) == 0:
		return -1
	}
	for i := 0; i < len(v.Prerelease) && i < len(other.Prerelease); i++ {
		a, b := v.Prerelease[i], other.Prerelease[i]
		aNum, aErr := strconv.Atoi(a)
		bNum, bErr := strconv.Atoi(b)
		switch {
		case aErr == nil && bErr == nil:
			if c := compareInt(aNum, bNum); c != 0 {
				return c
			}
		case aErr == nil && bErr != nil:
			return -1 // 数字标识优先级低于字母数字标识
		case aErr != nil && bErr == nil:
			return 1
		default:
			if c := strings.Compare(a, b); c != 0 {
				return c
			}
		}
	}
	return compareInt(len(v.Prerelease), len(other.Prerelease))
}

func compareInt(a, b int) int {
	if a < b {
		return -1
	}
	if a > b {
		return 1
	}
	return 0
}

// Range 是版本约束的合取（AND）集合。
type Range []rangeConstraint

type rangeConstraint struct {
	op string
	v  SemVer
}

// ParseRange 解析版本范围表达式。逗号分隔的多个约束按 AND 组合；
// 约束之间也允许以空白分隔（如 ">=1.0.0 <2.0.0"）；
// 支持 >= <= > < = == !=、波浪号 ~、脱字符 ^ 以及 x/X/* 通配段。
func ParseRange(expr string) (Range, error) {
	expr = strings.TrimSpace(expr)
	if expr == "" {
		return nil, fmt.Errorf("configcenter: 空版本范围")
	}
	var rangeSet Range
	for _, token := range splitRangeConstraints(expr) {
		token = strings.TrimSpace(token)
		if token == "" {
			continue
		}
		constraints, err := parseConstraint(token)
		if err != nil {
			return nil, err
		}
		rangeSet = append(rangeSet, constraints...)
	}
	if len(rangeSet) == 0 {
		return nil, fmt.Errorf("configcenter: 空版本范围 %q", expr)
	}
	return rangeSet, nil
}

// splitRangeConstraints 按逗号切分，并在“空白 + 操作符起始”的边界
// 进一步切分空格分隔的约束；操作符与其版本之间的空白（如 ">= 1.0.0"）
// 不会被误切。
func splitRangeConstraints(expr string) []string {
	var chunks []string
	start := 0
	for i := 0; i < len(expr); i++ {
		if expr[i] == ',' {
			chunks = append(chunks, expr[start:i])
			start = i + 1
			continue
		}
		if expr[i] != ' ' && expr[i] != '\t' {
			continue
		}
		j := i
		for j < len(expr) && (expr[j] == ' ' || expr[j] == '\t') {
			j++
		}
		if j < len(expr) && j > start && rangeOperatorAt(expr[j:]) {
			chunks = append(chunks, expr[start:i])
			start = j
			i = j - 1
		}
	}
	chunks = append(chunks, expr[start:])
	return chunks
}

func rangeOperatorAt(s string) bool {
	for _, op := range []string{">=", "<=", "==", "!=", "~", "^", ">", "<", "="} {
		if strings.HasPrefix(s, op) {
			return true
		}
	}
	return false
}

func parseConstraint(token string) (Range, error) {
	op := "="
	rest := token
	for _, candidate := range []string{">=", "<=", "==", "!=", "~", "^", ">", "<", "="} {
		if strings.HasPrefix(token, candidate) {
			op = candidate
			rest = strings.TrimSpace(strings.TrimPrefix(token, candidate))
			break
		}
	}
	if rest == "" {
		return nil, fmt.Errorf("configcenter: 版本约束缺少版本: %q", token)
	}
	if isWildcardVersion(rest) {
		return parseWildcard(rest)
	}

	parts := strings.Split(strings.TrimPrefix(strings.TrimSpace(rest), "v"), ".")
	explicit := make([]int, 0, 3)
	for _, part := range parts {
		n, err := strconv.Atoi(strings.TrimSpace(part))
		if err != nil || n < 0 {
			return nil, fmt.Errorf("configcenter: 非法版本约束 %q", token)
		}
		explicit = append(explicit, n)
	}
	v, err := ParseSemVer(rest)
	if err != nil {
		return nil, err
	}

	switch op {
	case "=", "==":
		return Range{{op: "=", v: v}}, nil
	case "!=":
		return Range{{op: "!=", v: v}}, nil
	case ">":
		return Range{{op: ">", v: v}}, nil
	case "<":
		return Range{{op: "<", v: v}}, nil
	case ">=":
		return Range{{op: ">=", v: v}}, nil
	case "<=":
		return Range{{op: "<=", v: v}}, nil
	case "~":
		lower, upper := tildeBounds(explicit)
		return Range{{op: ">=", v: lower}, {op: "<", v: upper}}, nil
	case "^":
		lower, upper := caretBounds(explicit)
		return Range{{op: ">=", v: lower}, {op: "<", v: upper}}, nil
	default:
		return nil, fmt.Errorf("configcenter: 未知版本操作符 %q", op)
	}
}

// tildeBounds 实现 ~ 约束：~1.2.3 / ~1.2 => [1.2.0,1.3.0)，~1 => [1.0.0,2.0.0)。
func tildeBounds(explicit []int) (SemVer, SemVer) {
	major, minor, patch := padVersionParts(explicit)
	lower := SemVer{Major: major, Minor: minor, Patch: patch}
	if len(explicit) >= 2 {
		return lower, SemVer{Major: major, Minor: minor + 1}
	}
	return lower, SemVer{Major: major + 1}
}

// caretBounds 实现 ^ 约束：^1.2.3 => [1.2.3,2.0.0)；^0.2.3 => [0.2.3,0.3.0)；
// ^0.0.3 => [0.0.3,0.0.4)；^0.0 => [0.0.0,0.1.0)；^0 => [0.0.0,1.0.0)。
func caretBounds(explicit []int) (SemVer, SemVer) {
	major, minor, patch := padVersionParts(explicit)
	lower := SemVer{Major: major, Minor: minor, Patch: patch}
	switch {
	case major > 0:
		return lower, SemVer{Major: major + 1}
	case minor > 0:
		return lower, SemVer{Major: 0, Minor: minor + 1}
	case len(explicit) >= 3:
		return lower, SemVer{Major: 0, Minor: 0, Patch: patch + 1}
	case len(explicit) == 2:
		return lower, SemVer{Major: 0, Minor: 1}
	default:
		return lower, SemVer{Major: 1}
	}
}

func padVersionParts(explicit []int) (major, minor, patch int) {
	if len(explicit) >= 1 {
		major = explicit[0]
	}
	if len(explicit) >= 2 {
		minor = explicit[1]
	}
	if len(explicit) >= 3 {
		patch = explicit[2]
	}
	return
}

func isWildcardVersion(s string) bool {
	s = strings.TrimSpace(s)
	if s == "*" || s == "x" || s == "X" {
		return true
	}
	for _, part := range strings.Split(s, ".") {
		if part == "*" || part == "x" || part == "X" {
			return true
		}
	}
	return false
}

// parseWildcard 处理 1.x / 1.* / 1.2.x 等通配范围。
func parseWildcard(expr string) (Range, error) {
	parts := strings.Split(strings.TrimSpace(expr), ".")
	numeric := make([]int, 0, len(parts))
	for _, part := range parts {
		part = strings.TrimSpace(part)
		if part == "*" || part == "x" || part == "X" || part == "" {
			break
		}
		n, err := strconv.Atoi(part)
		if err != nil || n < 0 {
			return nil, fmt.Errorf("configcenter: 非法通配版本 %q", expr)
		}
		numeric = append(numeric, n)
	}
	if len(numeric) == 0 {
		return Range{{op: ">=", v: SemVer{}}}, nil
	}
	lower, upper := tildeBounds(numeric)
	// 1.x 语义与 ~1 相同（跨 minor），1.2.x 与 ~1.2 相同。
	return Range{{op: ">=", v: lower}, {op: "<", v: upper}}, nil
}

// Contains 判断版本 v 是否满足整个范围。
func (r Range) Contains(v SemVer) bool {
	for _, constraint := range r {
		if !constraint.matches(v) {
			return false
		}
	}
	return true
}

func (c rangeConstraint) matches(v SemVer) bool {
	comparison := v.Compare(c.v)
	switch c.op {
	case "=", "==":
		return comparison == 0
	case "!=":
		return comparison != 0
	case ">":
		return comparison > 0
	case "<":
		return comparison < 0
	case ">=":
		return comparison >= 0
	case "<=":
		return comparison <= 0
	default:
		return false
	}
}

// MatchVersionRange 解析 range 并判断 version 是否命中，供规则求值复用。
func MatchVersionRange(rangeExpr, version string) (bool, error) {
	r, err := ParseRange(rangeExpr)
	if err != nil {
		return false, err
	}
	v, err := ParseSemVer(version)
	if err != nil {
		return false, err
	}
	return r.Contains(v), nil
}
