package configcenter

import "time"

// Entry 是单个配置键在某一层中的声明。
//
// Tombstone 为 true 时表示显式删除标记：合成时屏蔽所有低优先级层中
// 同名键；Tombstone 条目的 Value 无意义。普通条目以 Value 为准。
type Entry struct {
	Value     string `json:"value,omitempty"`
	Tombstone bool   `json:"tombstone,omitempty"`
}

// ValueEntry 构造普通值条目。
func ValueEntry(value string) Entry { return Entry{Value: value} }

// TombstoneEntry 构造显式墓碑删除条目。
func TombstoneEntry() Entry { return Entry{Tombstone: true} }

// LayerID 标识分层合成链路中的严格优先级层（数值越大优先级越高）。
type LayerID int

const (
	// LayerPublic 公共 Namespace，最低优先级。
	LayerPublic LayerID = iota
	// LayerCluster 集群级默认覆盖。
	LayerCluster
	// LayerApp 应用私有 / 环境私有项。
	LayerApp
	// LayerCanary 命中的灰度分支，最高优先级（合成时动态叠加，不可直接写入）。
	LayerCanary
)

// String 返回层名，便于日志与测试输出。
func (l LayerID) String() string {
	switch l {
	case LayerPublic:
		return "public"
	case LayerCluster:
		return "cluster"
	case LayerApp:
		return "app"
	case LayerCanary:
		return "canary"
	default:
		return "unknown"
	}
}

// Instance 是一个配置客户端实例的身份与匹配标签。
type Instance struct {
	AppID      string            `json:"appId"`
	InstanceID string            `json:"instanceId"`
	IP         string            `json:"ip,omitempty"`
	Env        string            `json:"env,omitempty"`
	Region     string            `json:"region,omitempty"`
	Cluster    string            `json:"cluster,omitempty"`
	Version    string            `json:"version,omitempty"` // 语义版本，如 2.1.0
	Labels     map[string]string `json:"labels,omitempty"`  // 额外自定义标签
}

// Tag 解析规则标签键对应的值。已知键 ip/env/region/cluster/version/
// instanceId/app 取结构化字段，其余键回退到 Labels。
func (in Instance) Tag(key string) string {
	switch key {
	case "ip", "IP":
		return in.IP
	case "env", "environment":
		return in.Env
	case "region":
		return in.Region
	case "cluster":
		return in.Cluster
	case "version", "semver":
		return in.Version
	case "instanceId", "instance_id", "instance":
		return in.InstanceID
	case "app", "appId", "app_id":
		return in.AppID
	default:
		if in.Labels != nil {
			return in.Labels[key]
		}
		return ""
	}
}

// Operator 是标签谓词的比较操作符。
type Operator string

const (
	OpEq       Operator = "eq"       // 字符串相等
	OpNe       Operator = "ne"       // 字符串不等
	OpIn       Operator = "in"       // 标签值属于 Values（或 Value 逗号列表）
	OpNotIn    Operator = "notin"    // 标签值不属于集合
	OpPrefix   Operator = "prefix"   // 前缀匹配
	OpSuffix   Operator = "suffix"   // 后缀匹配
	OpContains Operator = "contains" // 子串匹配
	OpSemVer   Operator = "semver"   // version 落在 Value 描述的语义版本范围内
)

// Predicate 是针对实例标签的一个布尔条件。同一规则内多个谓词按 AND 复合。
type Predicate struct {
	Key    string   `json:"key"`
	Op     Operator `json:"op"`
	Value  string   `json:"value,omitempty"`
	Values []string `json:"values,omitempty"`
}

// Match 判断谓词对实例是否成立。
func (p Predicate) Match(in Instance) bool {
	actual := in.Tag(p.Key)
	switch p.Op {
	case OpEq:
		return actual == p.Value
	case OpNe:
		return actual != p.Value
	case OpIn:
		return containsString(p.valueSet(), actual)
	case OpNotIn:
		return !containsString(p.valueSet(), actual)
	case OpPrefix:
		return hasPrefix(actual, p.Value)
	case OpSuffix:
		return hasSuffix(actual, p.Value)
	case OpContains:
		return containsSubstring(actual, p.Value)
	case OpSemVer:
		ok, err := MatchVersionRange(p.Value, actual)
		return err == nil && ok
	default:
		return false
	}
}

func (p Predicate) valueSet() []string {
	if len(p.Values) > 0 {
		return p.Values
	}
	if p.Value == "" {
		return nil
	}
	return splitComma(p.Value)
}

// PercentRule 描述确定性百分比灰度：
// bucket = FNV-1a-64(app + instanceID + salt) % 10000，
// 当 bucket < Weight（Weight 取值 0..10000）时命中。
type PercentRule struct {
	Salt   string `json:"salt"`
	Weight int    `json:"weight"`
}

// Hit 判断百分比分流是否命中该实例。
func (p PercentRule) Hit(in Instance) bool {
	return InPercent(in.AppID, in.InstanceID, p.Salt, p.Weight)
}

// Rule 是一条带显式优先级的灰度路由规则。
//
// 多条规则并存时按 Priority 升序求值（数值越小优先级越高），
// 同优先级按注册顺序（Seq）稳定排序；第一条完全命中的规则
// 决定实例使用的灰度分支。规则的 Match 谓词为 AND 复合，
// Percent 非空时还需通过确定性桶判定。
type Rule struct {
	ID        string       `json:"id"`
	Priority  int          `json:"priority"`
	Enabled   bool         `json:"enabled"`
	Match     []Predicate  `json:"match"`
	Percent   *PercentRule `json:"percent,omitempty"`
	BranchID  string       `json:"branchId"`
	CreatedAt time.Time    `json:"createdAt"`
	Seq       uint64       `json:"seq"`
}

// Matches 判断规则是否对实例完全命中（谓词 AND + 百分比桶）。
func (r *Rule) Matches(in Instance) bool {
	if r == nil || !r.Enabled {
		return false
	}
	for _, predicate := range r.Match {
		if !predicate.Match(in) {
			return false
		}
	}
	if r.Percent != nil && !r.Percent.Hit(in) {
		return false
	}
	return true
}

// BranchRevision 是灰度分支某一版本的不可变增量快照
// （按命名空间组织的层条目，含墓碑）。
type BranchRevision struct {
	Revision   int64                       `json:"revision"`
	CreatedAt  time.Time                   `json:"createdAt"`
	Note       string                      `json:"note,omitempty"`
	Namespaces map[string]map[string]Entry `json:"namespaces"`
}

// CanaryBranch 是一个灰度分支：携带按命名空间组织的覆盖条目。
// 每次 UpsertBranch 都会生成新的不可变 Revision 并追加历史快照。
type CanaryBranch struct {
	ID          string                      `json:"id"`
	Description string                      `json:"description,omitempty"`
	Enabled     bool                        `json:"enabled"`
	Revision    int64                       `json:"revision"`
	Namespaces  map[string]map[string]Entry `json:"namespaces"`
	Revisions   []BranchRevision            `json:"revisions,omitempty"`
	CreatedAt   time.Time                   `json:"createdAt"`
	UpdatedAt   time.Time                   `json:"updatedAt"`
}

// Release 是某命名空间主干的不可变发布快照。
// 其中三层 map 均为深拷贝，引擎发布后不再修改；回滚只是把
// 当前指针切到某个历史 Release，并把工作层恢复为其冻结快照。
type Release struct {
	ID        string                      `json:"id"`
	Namespace string                      `json:"namespace"`
	Seq       int64                       `json:"seq"`
	Reason    string                      `json:"reason"`
	CreatedAt time.Time                   `json:"createdAt"`
	Public    map[string]Entry            `json:"public"`
	Cluster   map[string]map[string]Entry `json:"cluster"`
	App       map[string]Entry            `json:"app"`
}

// View 是单个实例在单个命名空间上的最终合成视图。
type View struct {
	Namespace string `json:"namespace"`
	// ReleaseID 是该最终合成视图的有效版本令牌：
	// 未命中灰度时等于主干 Release.ID；命中灰度时为
	// "<trunkReleaseID>|<branchID>:<branchRevision>"。
	ReleaseID string            `json:"releaseId"`
	TrunkID   string            `json:"trunkId"`
	Hash      string            `json:"hash"`
	Entries   map[string]string `json:"entries"`
	Matched   bool              `json:"matchedCanary"`
	RuleID    string            `json:"ruleId,omitempty"`
	BranchID  string            `json:"branchId,omitempty"`
	BranchRev int64             `json:"branchRevision,omitempty"`
}

// EntryOp 是相对客户端所持版本的单键增量操作。
type EntryOp struct {
	Key   string `json:"key"`
	Op    string `json:"op"` // "upsert" 或 "delete"
	Value string `json:"value,omitempty"`
}

// Change 描述长轮询中一个发生变化的命名空间的最新视图与差量。
type Change struct {
	ReleaseID string            `json:"releaseId"`
	Hash      string            `json:"hash"`
	Entries   map[string]string `json:"entries"`
	Delta     []EntryOp         `json:"delta,omitempty"`
}

// PollRequest 是一次长轮询请求。Vector 为客户端当前持有的
// namespace -> 有效 ReleaseID 向量。
type PollRequest struct {
	Instance Instance          `json:"instance"`
	Vector   map[string]string `json:"vector"`
	Timeout  time.Duration     `json:"-"`
}

// PollResponse 是长轮询结果；TimedOut 为 true 表示等待超时且视图无变化。
type PollResponse struct {
	TimedOut bool              `json:"timedOut"`
	Changes  map[string]Change `json:"changes,omitempty"`
}
