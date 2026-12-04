package configcenter

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

// 引擎级哨兵错误，调用方可用 errors.Is 判定。
var (
	ErrNamespaceNotFound = errors.New("configcenter: namespace 不存在")
	ErrNamespaceExists   = errors.New("configcenter: namespace 已存在")
	ErrNoRelease         = errors.New("configcenter: namespace 尚无任何发布")
	ErrReleaseNotFound   = errors.New("configcenter: release 不存在")
	ErrBranchNotFound    = errors.New("configcenter: canary branch 不存在")
	ErrRuleNotFound      = errors.New("configcenter: rule 不存在")
	ErrInvalidID         = errors.New("configcenter: 非法 ID（仅允许字母数字、点、下划线、连字符）")
	ErrEmptyKey          = errors.New("configcenter: 配置键不能为空")
	ErrInvalidRule       = errors.New("configcenter: 非法灰度规则")
)

// validID 校验分支/规则/命名空间 ID 的字符集，保证有效版本令牌
// 以 '|' 与 ':' 作为分隔符时无歧义。
func validID(id string) bool {
	if id == "" || len(id) > 128 {
		return false
	}
	for _, r := range id {
		switch {
		case r >= 'a' && r <= 'z':
		case r >= 'A' && r <= 'Z':
		case r >= '0' && r <= '9':
		case r == '.' || r == '_' || r == '-':
		default:
			return false
		}
	}
	return true
}

// Center 是单个应用的配置合成与通知引擎，可直接嵌入服务端进程。
//
// 所有状态变更都在同一把读写锁内原子提交；提交后由长轮询中枢
// 按每个等待实例的最终合成视图做精准唤醒。Center 自身不绑定网络，
// HTTP 适配见 Handler。
type Center struct {
	app string

	mu         sync.RWMutex
	namespaces map[string]*namespaceState

	rules   []*Rule
	ruleSeq uint64

	branches    map[string]*CanaryBranch
	branchOrder []string

	hub *pollHub
}

type namespaceState struct {
	name     string
	public   map[string]Entry
	cluster  map[string]map[string]Entry
	app      map[string]Entry
	releases []*Release
	byID     map[string]*Release
	seq      int64
	current  *Release
}

// NewCenter 创建绑定到 appID 的引擎实例。
func NewCenter(appID string) *Center {
	return &Center{
		app:        appID,
		namespaces: make(map[string]*namespaceState),
		branches:   make(map[string]*CanaryBranch),
		hub:        newPollHub(),
	}
}

// AppID 返回引擎绑定的应用 ID（FNV 分流以此为准）。
func (c *Center) AppID() string { return c.app }

// normalize 保证实例携带引擎所属 app，使 FNV 输入恒为 app + instanceID + salt。
func (c *Center) normalize(in Instance) Instance {
	in.AppID = c.app
	return in
}

// CreateNamespace 创建命名空间。重复创建返回 ErrNamespaceExists。
func (c *Center) CreateNamespace(name string) error {
	if !validID(name) {
		return fmt.Errorf("%w: %q", ErrInvalidID, name)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if _, ok := c.namespaces[name]; ok {
		return fmt.Errorf("%w: %s", ErrNamespaceExists, name)
	}
	c.namespaces[name] = &namespaceState{
		name:    name,
		public:  map[string]Entry{},
		cluster: map[string]map[string]Entry{},
		app:     map[string]Entry{},
		byID:    map[string]*Release{},
	}
	return nil
}

// Namespaces 返回全部命名空间名（字典序）。
func (c *Center) Namespaces() []string {
	c.mu.RLock()
	defer c.mu.RUnlock()
	names := make([]string, 0, len(c.namespaces))
	for name := range c.namespaces {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// Update 在写锁内执行状态变更，提交成功后触发精准通知扇出。
// 所有公开写方法都经此入口，保证多步变更（如转正）的原子性。
func (c *Center) Update(fn func() error) error {
	c.mu.Lock()
	err := fn()
	c.mu.Unlock()
	if err == nil {
		c.hub.broadcast(c)
	}
	return err
}

func (c *Center) ensureNamespaceLocked(name string) *namespaceState {
	st := c.namespaces[name]
	if st == nil {
		st = &namespaceState{
			name:    name,
			public:  map[string]Entry{},
			cluster: map[string]map[string]Entry{},
			app:     map[string]Entry{},
			byID:    map[string]*Release{},
		}
		c.namespaces[name] = st
	}
	return st
}

// SetEntry 写入指定基础层的一个键。LayerCanary 不可直接写入
// （灰度条目只能通过分支管理）。每次成功写入都会原子发布一个
// 新的不可变主干 Release。
func (c *Center) SetEntry(ns string, layer LayerID, cluster, key string, entry Entry) error {
	if key == "" {
		return ErrEmptyKey
	}
	if layer == LayerCanary {
		return fmt.Errorf("configcenter: 灰度层只能通过 CanaryBranch 变更")
	}
	return c.Update(func() error {
		st := c.ensureNamespaceLocked(ns)
		switch layer {
		case LayerPublic:
			if st.public == nil {
				st.public = map[string]Entry{}
			}
			st.public[key] = entry
		case LayerCluster:
			if st.cluster == nil {
				st.cluster = map[string]map[string]Entry{}
			}
			layerMap := st.cluster[cluster]
			if layerMap == nil {
				layerMap = map[string]Entry{}
				st.cluster[cluster] = layerMap
			}
			layerMap[key] = entry
		case LayerApp:
			if st.app == nil {
				st.app = map[string]Entry{}
			}
			st.app[key] = entry
		default:
			return fmt.Errorf("configcenter: 不可写层级 %d", layer)
		}
		c.publishLocked(st, "layer-change")
		return nil
	})
}

// PutPublic/PutCluster/PutApp 是写入普通值条目的便捷方法。
func (c *Center) PutPublic(ns, key, value string) error {
	return c.SetEntry(ns, LayerPublic, "", key, ValueEntry(value))
}

func (c *Center) PutCluster(ns, cluster, key, value string) error {
	return c.SetEntry(ns, LayerCluster, cluster, key, ValueEntry(value))
}

func (c *Center) PutApp(ns, key, value string) error {
	return c.SetEntry(ns, LayerApp, "", key, ValueEntry(value))
}

// TombstonePublic/TombstoneCluster/TombstoneApp 在高层写入显式墓碑。
func (c *Center) TombstonePublic(ns, key string) error {
	return c.SetEntry(ns, LayerPublic, "", key, TombstoneEntry())
}

func (c *Center) TombstoneCluster(ns, cluster, key string) error {
	return c.SetEntry(ns, LayerCluster, cluster, key, TombstoneEntry())
}

func (c *Center) TombstoneApp(ns, key string) error {
	return c.SetEntry(ns, LayerApp, "", key, TombstoneEntry())
}

// ApplyLayer 批量写入一层的条目（值或墓碑），整批只发布一个 Release。
func (c *Center) ApplyLayer(ns string, layer LayerID, cluster string, entries map[string]Entry) error {
	if layer == LayerCanary {
		return fmt.Errorf("configcenter: 灰度层只能通过 CanaryBranch 变更")
	}
	return c.Update(func() error {
		st := c.ensureNamespaceLocked(ns)
		var target map[string]Entry
		switch layer {
		case LayerPublic:
			if st.public == nil {
				st.public = map[string]Entry{}
			}
			target = st.public
		case LayerCluster:
			if st.cluster == nil {
				st.cluster = map[string]map[string]Entry{}
			}
			target = st.cluster[cluster]
			if target == nil {
				target = map[string]Entry{}
				st.cluster[cluster] = target
			}
		case LayerApp:
			if st.app == nil {
				st.app = map[string]Entry{}
			}
			target = st.app
		default:
			return fmt.Errorf("configcenter: 不可写层级 %d", layer)
		}
		for key, entry := range entries {
			if key == "" {
				return ErrEmptyKey
			}
			target[key] = entry
		}
		c.publishLocked(st, "layer-batch")
		return nil
	})
}

// publishLocked 基于当前工作层深拷贝生成不可变 Release 并切换当前指针。
// 调用方必须持有 c.mu 写锁。
func (c *Center) publishLocked(st *namespaceState, reason string) *Release {
	st.seq++
	release := &Release{
		ID:        fmt.Sprintf("rel-%d", st.seq),
		Namespace: st.name,
		Seq:       st.seq,
		Reason:    reason,
		CreatedAt: time.Now(),
		Public:    cloneEntryMap(st.public),
		Cluster:   cloneClusterMap(st.cluster),
		App:       cloneEntryMap(st.app),
	}
	st.releases = append(st.releases, release)
	st.byID[release.ID] = release
	st.current = release
	return release
}

// CurrentRelease 返回命名空间当前主干 Release 的深拷贝。
func (c *Center) CurrentRelease(ns string) (*Release, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	st := c.namespaces[ns]
	if st == nil || st.current == nil {
		return nil, false
	}
	return cloneRelease(st.current), true
}

// Releases 按发布顺序返回命名空间全部历史 Release 的深拷贝。
func (c *Center) Releases(ns string) []*Release {
	c.mu.RLock()
	defer c.mu.RUnlock()
	st := c.namespaces[ns]
	if st == nil {
		return nil
	}
	out := make([]*Release, 0, len(st.releases))
	for _, rel := range st.releases {
		out = append(out, cloneRelease(rel))
	}
	return out
}

// TrunkEntries 合成指定集群下当前主干（不含灰度）的键值，主要供调试与测试。
func (c *Center) TrunkEntries(ns, cluster string) (map[string]string, error) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	st := c.namespaces[ns]
	if st == nil || st.current == nil {
		return nil, fmt.Errorf("%w: %s", ErrNamespaceNotFound, ns)
	}
	return mergeTrunkLocked(st.current, cluster), nil
}

// UpsertBranch 创建或更新灰度分支。更新时保留分支 ID 与启用状态，
// 生成新的不可变 Revision 并追加历史快照；随后精准通知受影响实例。
func (c *Center) UpsertBranch(branch *CanaryBranch) error {
	if branch == nil || !validID(branch.ID) {
		return fmt.Errorf("%w: branch", ErrInvalidID)
	}
	if err := validateBranchNamespaces(branch.Namespaces); err != nil {
		return err
	}
	return c.Update(func() error {
		now := time.Now()
		existing := c.branches[branch.ID]
		if existing == nil {
			snapshot := cloneBranchNamespaces(branch.Namespaces)
			created := &CanaryBranch{
				ID:          branch.ID,
				Description: branch.Description,
				Enabled:     true,
				Revision:    1,
				Namespaces:  snapshot,
				Revisions: []BranchRevision{{
					Revision:   1,
					CreatedAt:  now,
					Note:       branch.Description,
					Namespaces: cloneBranchNamespaces(snapshot),
				}},
				CreatedAt: now,
				UpdatedAt: now,
			}
			c.branches[branch.ID] = created
			c.branchOrder = append(c.branchOrder, branch.ID)
			return nil
		}
		existing.Description = branch.Description
		existing.Namespaces = cloneBranchNamespaces(branch.Namespaces)
		existing.Revision++
		existing.UpdatedAt = now
		existing.Revisions = append(existing.Revisions, BranchRevision{
			Revision:   existing.Revision,
			CreatedAt:  now,
			Note:       branch.Description,
			Namespaces: cloneBranchNamespaces(existing.Namespaces),
		})
		return nil
	})
}

// SetBranchEnabled 启用/停用分支（停用后不再被规则选中）。
func (c *Center) SetBranchEnabled(branchID string, enabled bool) error {
	return c.Update(func() error {
		branch := c.branches[branchID]
		if branch == nil {
			return fmt.Errorf("%w: %s", ErrBranchNotFound, branchID)
		}
		branch.Enabled = enabled
		branch.UpdatedAt = time.Now()
		return nil
	})
}

// DeleteBranch 删除灰度分支及其规则引用保留但不再命中。
func (c *Center) DeleteBranch(branchID string) error {
	return c.Update(func() error {
		if _, ok := c.branches[branchID]; !ok {
			return fmt.Errorf("%w: %s", ErrBranchNotFound, branchID)
		}
		delete(c.branches, branchID)
		order := c.branchOrder[:0]
		for _, id := range c.branchOrder {
			if id != branchID {
				order = append(order, id)
			}
		}
		c.branchOrder = order
		return nil
	})
}

// GetBranch 返回分支的深拷贝。
func (c *Center) GetBranch(branchID string) (*CanaryBranch, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	branch := c.branches[branchID]
	if branch == nil {
		return nil, false
	}
	return cloneBranch(branch), true
}

// Branches 按注册顺序返回全部分支深拷贝。
func (c *Center) Branches() []*CanaryBranch {
	c.mu.RLock()
	defer c.mu.RUnlock()
	out := make([]*CanaryBranch, 0, len(c.branchOrder))
	for _, id := range c.branchOrder {
		if branch := c.branches[id]; branch != nil {
			out = append(out, cloneBranch(branch))
		}
	}
	return out
}

// UpsertRule 创建或按 ID 更新一条灰度规则。
func (c *Center) UpsertRule(rule *Rule) error {
	if rule == nil || !validID(rule.ID) {
		return fmt.Errorf("%w: rule", ErrInvalidID)
	}
	if !validID(rule.BranchID) {
		return fmt.Errorf("%w: branchId %q", ErrInvalidRule, rule.BranchID)
	}
	if err := validatePredicates(rule.Match); err != nil {
		return err
	}
	if rule.Percent != nil && (rule.Percent.Weight < 0 || rule.Percent.Weight > 10000) {
		return fmt.Errorf("%w: percent weight 必须在 0..10000", ErrInvalidRule)
	}
	return c.Update(func() error {
		now := time.Now()
		for i, existing := range c.rules {
			if existing.ID == rule.ID {
				rule.Seq = existing.Seq // 保持同优先级下的注册序稳定
				if rule.CreatedAt.IsZero() {
					rule.CreatedAt = existing.CreatedAt
				}
				if rule.CreatedAt.IsZero() {
					rule.CreatedAt = now
				}
				c.rules[i] = rule
				return nil
			}
		}
		c.ruleSeq++
		rule.Seq = c.ruleSeq
		if rule.CreatedAt.IsZero() {
			rule.CreatedAt = now
		}
		c.rules = append(c.rules, rule)
		return nil
	})
}

// SetRules 原子替换全部规则（测试与规则编排场景常用），
// 规则按切片顺序重新分配稳定 Seq。
func (c *Center) SetRules(rules []Rule) error {
	for i := range rules {
		if !validID(rules[i].ID) {
			return fmt.Errorf("%w: rule", ErrInvalidID)
		}
		if !validID(rules[i].BranchID) {
			return fmt.Errorf("%w: branchId %q", ErrInvalidRule, rules[i].BranchID)
		}
		if err := validatePredicates(rules[i].Match); err != nil {
			return err
		}
		if rules[i].Percent != nil && (rules[i].Percent.Weight < 0 || rules[i].Percent.Weight > 10000) {
			return fmt.Errorf("%w: percent weight 必须在 0..10000", ErrInvalidRule)
		}
	}
	return c.Update(func() error {
		now := time.Now()
		c.rules = c.rules[:0]
		c.ruleSeq = 0
		for i := range rules {
			rule := rules[i]
			c.ruleSeq++
			rule.Seq = c.ruleSeq
			if rule.CreatedAt.IsZero() {
				rule.CreatedAt = now
			}
			c.rules = append(c.rules, &rule)
		}
		return nil
	})
}

// DeleteRule 删除规则。
func (c *Center) DeleteRule(ruleID string) error {
	return c.Update(func() error {
		idx := -1
		for i, rule := range c.rules {
			if rule.ID == ruleID {
				idx = i
				break
			}
		}
		if idx < 0 {
			return fmt.Errorf("%w: %s", ErrRuleNotFound, ruleID)
		}
		c.rules = append(c.rules[:idx], c.rules[idx+1:]...)
		return nil
	})
}

// Rules 返回按求值顺序（Priority 升序、Seq 升序）排列的规则深拷贝。
func (c *Center) Rules() []Rule {
	c.mu.RLock()
	defer c.mu.RUnlock()
	ordered := c.orderedRulesLocked()
	out := make([]Rule, 0, len(ordered))
	for _, rule := range ordered {
		copy := *rule
		if rule.Match != nil {
			copy.Match = append([]Predicate(nil), rule.Match...)
		}
		if rule.Percent != nil {
			percent := *rule.Percent
			copy.Percent = &percent
		}
		out = append(out, copy)
	}
	return out
}

// orderedRulesLocked 返回排序后的规则指针切片；调用方持读锁。
func (c *Center) orderedRulesLocked() []*Rule {
	ordered := make([]*Rule, len(c.rules))
	copy(ordered, c.rules)
	sort.SliceStable(ordered, func(i, j int) bool {
		if ordered[i].Priority != ordered[j].Priority {
			return ordered[i].Priority < ordered[j].Priority
		}
		return ordered[i].Seq < ordered[j].Seq
	})
	return ordered
}

// matchLocked 按显式优先级返回首个完全命中且分支可用的规则与分支。
func (c *Center) matchLocked(in Instance) (*Rule, *CanaryBranch) {
	for _, rule := range c.orderedRulesLocked() {
		if !rule.Matches(in) {
			continue
		}
		branch := c.branches[rule.BranchID]
		if branch == nil || !branch.Enabled {
			continue
		}
		return rule, branch
	}
	return nil, nil
}

// Resolve 合成实例在指定命名空间上的最终视图（纯函数，不加锁外副作用）。
func (c *Center) Resolve(ns string, in Instance) (*View, error) {
	in = c.normalize(in)
	c.mu.RLock()
	defer c.mu.RUnlock()
	st := c.namespaces[ns]
	if st == nil {
		return nil, fmt.Errorf("%w: %q", ErrNamespaceNotFound, ns)
	}
	if st.current == nil {
		return nil, fmt.Errorf("%w: %q", ErrNoRelease, ns)
	}
	return c.resolveLocked(st, in, ns), nil
}

// ResolveAll 一次合成多个命名空间。
func (c *Center) ResolveAll(in Instance, namespaces []string) (map[string]*View, error) {
	in = c.normalize(in)
	c.mu.RLock()
	defer c.mu.RUnlock()
	out := make(map[string]*View, len(namespaces))
	for _, ns := range namespaces {
		st := c.namespaces[ns]
		if st == nil {
			return nil, fmt.Errorf("%w: %q", ErrNamespaceNotFound, ns)
		}
		if st.current == nil {
			return nil, fmt.Errorf("%w: %q", ErrNoRelease, ns)
		}
		out[ns] = c.resolveLocked(st, in, ns)
	}
	return out, nil
}

// resolveLocked 执行四层合并 + 灰度匹配 + 哈希/令牌计算。
// 调用方持 c.mu 读锁。
func (c *Center) resolveLocked(st *namespaceState, in Instance, ns string) *View {
	rel := st.current
	view := &View{
		Namespace: ns,
		TrunkID:   rel.ID,
		ReleaseID: rel.ID,
		Entries:   map[string]string{},
	}
	entries := mergeTrunkLocked(rel, in.Cluster)

	if rule, branch := c.matchLocked(in); branch != nil {
		view.Matched = true
		view.RuleID = rule.ID
		view.BranchID = branch.ID
		view.BranchRev = branch.Revision
		if delta := branch.Namespaces[ns]; len(delta) > 0 {
			applyEntryOverlay(entries, delta)
			view.ReleaseID = EffectiveToken(rel.ID, branch.ID, branch.Revision)
		}
	}
	view.Entries = entries
	view.Hash = ContentHash(entries)
	return view
}

// PromoteBranch 将灰度分支的全部命名空间增量原子折叠进各自主干的
// 应用私有层，并为每个受影响命名空间发布一个新的不可变 Release。
// 提交后所有长轮询客户端都会因主干 ReleaseID 变化被唤醒。
func (c *Center) PromoteBranch(branchID string) (*PromotionResult, error) {
	result := &PromotionResult{BranchID: branchID, Releases: map[string]*Release{}}
	err := c.Update(func() error {
		branch := c.branches[branchID]
		if branch == nil {
			return fmt.Errorf("%w: %s", ErrBranchNotFound, branchID)
		}
		if !branch.Enabled {
			return fmt.Errorf("configcenter: 分支 %q 已停用，不能转正", branchID)
		}
		// 单次写锁内完成所有命名空间的折叠与发布，构成原子事务。
		for ns, delta := range branch.Namespaces {
			st := c.ensureNamespaceLocked(ns)
			if st.app == nil {
				st.app = map[string]Entry{}
			}
			for key, entry := range delta {
				if key == "" {
					return ErrEmptyKey
				}
				// 灰度层是最高优先级层；折叠进应用私有层后语义等价：
				// 值覆盖低层同名键，墓碑继续屏蔽公共/集群层。
				st.app[key] = entry
			}
			rel := c.publishLocked(st, "promote:"+branchID)
			result.Releases[ns] = cloneRelease(rel)
		}
		return nil
	})
	if err != nil {
		return nil, err
	}
	return result, nil
}

// PromotionResult 是转正事务的结果：每个受影响命名空间对应一个新 Release。
type PromotionResult struct {
	BranchID string              `json:"branchId"`
	Releases map[string]*Release `json:"releases"`
}

// Rollback 一键回滚命名空间主干到任意历史 ReleaseID：
// 恢复该 Release 的冻结层快照并把当前指针切回它（历史 Release 不可变），
// 随后通知所有持有更新版本向量的实例。
func (c *Center) Rollback(ns, releaseID string) (*Release, error) {
	var target *Release
	err := c.Update(func() error {
		st := c.namespaces[ns]
		if st == nil {
			return fmt.Errorf("%w: %s", ErrNamespaceNotFound, ns)
		}
		rel := st.byID[releaseID]
		if rel == nil {
			return fmt.Errorf("%w: %s", ErrReleaseNotFound, releaseID)
		}
		st.public = cloneEntryMap(rel.Public)
		st.cluster = cloneClusterMap(rel.Cluster)
		st.app = cloneEntryMap(rel.App)
		st.current = rel
		target = rel
		return nil
	})
	if err != nil {
		return nil, err
	}
	return cloneRelease(target), nil
}

// WaitingCount 返回当前挂起的长轮询客户端数（可观测/测试同步用）。
func (c *Center) WaitingCount() int { return c.hub.count() }

// EffectiveToken 构造最终合成视图的有效 ReleaseID 令牌。
func EffectiveToken(trunkID, branchID string, branchRevision int64) string {
	return trunkID + "|" + branchID + ":" + strconv.FormatInt(branchRevision, 10)
}

// ParseEffectiveToken 解析有效版本令牌；普通主干 ID 原样返回。
func ParseEffectiveToken(token string) (trunkID, branchID string, branchRevision int64, ok bool) {
	pipe := strings.IndexByte(token, '|')
	if pipe < 0 {
		return token, "", 0, true
	}
	trunkID = token[:pipe]
	rest := token[pipe+1:]
	colon := strings.LastIndexByte(rest, ':')
	if colon <= 0 || colon == len(rest)-1 {
		return "", "", 0, false
	}
	branchID = rest[:colon]
	revision, err := strconv.ParseInt(rest[colon+1:], 10, 64)
	if err != nil {
		return "", "", 0, false
	}
	return trunkID, branchID, revision, true
}

// ContentHash 对最终键值做规范化 SHA-256（键排序 + 长度无关分隔），
// 相同内容恒得相同哈希。
func ContentHash(entries map[string]string) string {
	h := sha256.New()
	keys := make([]string, 0, len(entries))
	for key := range entries {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	for _, key := range keys {
		_, _ = h.Write([]byte(key))
		_, _ = h.Write([]byte{0})
		_, _ = h.Write([]byte(entries[key]))
		_, _ = h.Write([]byte{0, '\n'})
	}
	return hex.EncodeToString(h.Sum(nil))
}

// mergeTrunkLocked 按 公共 -> 集群(指定集群) -> 应用私有 的顺序合并，
// 墓碑删除累积结果中的同名键。调用方持读锁。
func mergeTrunkLocked(rel *Release, cluster string) map[string]string {
	layers := []map[string]Entry{rel.Public}
	clusterLayer := rel.Cluster[cluster]
	if clusterLayer == nil && cluster != "" {
		clusterLayer = rel.Cluster[""]
	}
	if clusterLayer != nil {
		layers = append(layers, clusterLayer)
	}
	layers = append(layers, rel.App)
	return mergeEntryLayers(layers...)
}

// mergeEntryLayers 从低到高合并多层 Entry：高层普通值覆盖，
// 高层墓碑删除低层累积键。纯函数。
func mergeEntryLayers(layers ...map[string]Entry) map[string]string {
	result := make(map[string]string)
	for _, layer := range layers {
		for key, entry := range layer {
			if entry.Tombstone {
				delete(result, key)
			} else {
				result[key] = entry.Value
			}
		}
	}
	return result
}

// applyEntryOverlay 将灰度增量叠加到已合成的键值上（支持墓碑删除）。
func applyEntryOverlay(entries map[string]string, overlay map[string]Entry) {
	for key, entry := range overlay {
		if entry.Tombstone {
			delete(entries, key)
		} else {
			entries[key] = entry.Value
		}
	}
}

// DiffEntries 计算 old -> current 的单键增量操作，按键排序。
func DiffEntries(oldView, current map[string]string) []EntryOp {
	keySet := make(map[string]struct{})
	for key := range oldView {
		keySet[key] = struct{}{}
	}
	for key := range current {
		keySet[key] = struct{}{}
	}
	keys := make([]string, 0, len(keySet))
	for key := range keySet {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	var ops []EntryOp
	for _, key := range keys {
		oldValue, oldOK := oldView[key]
		newValue, newOK := current[key]
		switch {
		case newOK && (!oldOK || oldValue != newValue):
			ops = append(ops, EntryOp{Key: key, Op: "upsert", Value: newValue})
		case oldOK && !newOK:
			ops = append(ops, EntryOp{Key: key, Op: "delete"})
		}
	}
	return ops
}

func validatePredicates(predicates []Predicate) error {
	for _, predicate := range predicates {
		if predicate.Key == "" {
			return fmt.Errorf("%w: 谓词键不能为空", ErrInvalidRule)
		}
		if predicate.Op == OpSemVer {
			if _, err := ParseRange(predicate.Value); err != nil {
				return fmt.Errorf("%w: version 范围非法: %v", ErrInvalidRule, err)
			}
		}
	}
	return nil
}

func validateBranchNamespaces(namespaces map[string]map[string]Entry) error {
	for ns, entries := range namespaces {
		if !validID(ns) {
			return fmt.Errorf("%w: namespace %q", ErrInvalidID, ns)
		}
		for key := range entries {
			if key == "" {
				return ErrEmptyKey
			}
		}
	}
	return nil
}

func cloneEntryMap(in map[string]Entry) map[string]Entry {
	if in == nil {
		return map[string]Entry{}
	}
	out := make(map[string]Entry, len(in))
	for key, entry := range in {
		out[key] = entry
	}
	return out
}

func cloneClusterMap(in map[string]map[string]Entry) map[string]map[string]Entry {
	if in == nil {
		return map[string]map[string]Entry{}
	}
	out := make(map[string]map[string]Entry, len(in))
	for cluster, entries := range in {
		out[cluster] = cloneEntryMap(entries)
	}
	return out
}

func cloneBranchNamespaces(in map[string]map[string]Entry) map[string]map[string]Entry {
	return cloneClusterMap(in)
}

func cloneStringMap(in map[string]string) map[string]string {
	if in == nil {
		return map[string]string{}
	}
	out := make(map[string]string, len(in))
	for key, value := range in {
		out[key] = value
	}
	return out
}

func cloneRelease(rel *Release) *Release {
	if rel == nil {
		return nil
	}
	return &Release{
		ID:        rel.ID,
		Namespace: rel.Namespace,
		Seq:       rel.Seq,
		Reason:    rel.Reason,
		CreatedAt: rel.CreatedAt,
		Public:    cloneEntryMap(rel.Public),
		Cluster:   cloneClusterMap(rel.Cluster),
		App:       cloneEntryMap(rel.App),
	}
}

func cloneBranch(branch *CanaryBranch) *CanaryBranch {
	if branch == nil {
		return nil
	}
	out := &CanaryBranch{
		ID:          branch.ID,
		Description: branch.Description,
		Enabled:     branch.Enabled,
		Revision:    branch.Revision,
		Namespaces:  cloneBranchNamespaces(branch.Namespaces),
		CreatedAt:   branch.CreatedAt,
		UpdatedAt:   branch.UpdatedAt,
	}
	if branch.Revisions != nil {
		out.Revisions = make([]BranchRevision, len(branch.Revisions))
		for i, rev := range branch.Revisions {
			out.Revisions[i] = BranchRevision{
				Revision:   rev.Revision,
				CreatedAt:  rev.CreatedAt,
				Note:       rev.Note,
				Namespaces: cloneBranchNamespaces(rev.Namespaces),
			}
		}
	}
	return out
}
