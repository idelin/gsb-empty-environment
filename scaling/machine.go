package scaling

import "time"

// Action 表示状态机本轮裁决出的动作类别。
type Action string

const (
	// ActionHold 目标副本数与当前一致，不下发扩缩容。
	ActionHold Action = "Hold"
	// ActionActivate 从 0 副本冷启动到 >0（Zero-to-One Activation）。
	ActionActivate Action = "Activate"
	// ActionScaleUp 目标副本数高于当前。
	ActionScaleUp Action = "ScaleUp"
	// ActionScaleDown 目标副本数低于当前（受步幅/速率治理）。
	ActionScaleDown Action = "ScaleDown"
)

// ReconcileInput 是一次状态机裁决的输入。
type ReconcileInput struct {
	// Now 本轮观测时间，由调度循环注入（测试可使用可控时钟）。
	Now time.Time
	// CurrentReplicas 调度对象当前实际副本数（来自集群观测）。
	CurrentReplicas int
	// Results 本轮各路 Scaler 的采样结果。
	Results []Result
}

// Decision 是一次裁决的完整输出。
type Decision struct {
	// Action 本轮动作。
	Action Action
	// Now 裁决时间。
	Now time.Time
	// CurrentReplicas 归一化后的当前副本数。
	CurrentReplicas int
	// WantedReplicas 零门/冷却抑制之后、缩容治理之前的期望目标。
	WantedReplicas int
	// TargetReplicas 经步幅钳位与速率限制后的最终目标副本数，供调度面下发。
	TargetReplicas int
	// AppliedDownStep 本轮实际被缩容治理允许的缩量步幅。
	AppliedDownStep int
	// Phase 聚合相位。
	Phase Phase
	// Aggregation 多路聚合明细。
	Aggregation Aggregation
	// InactiveSince 当前连续 Inactive 段起点；无 Inactive 段时为零值。
	InactiveSince time.Time
	// CooldownDeadline 冷却截止点 = InactiveSince + CooldownPeriod。
	CooldownDeadline time.Time
	// CooldownElapsed 当前时间是否已越过冷却截止点（边界时刻含等号）。
	CooldownElapsed bool
	// ScaleToZeroAllowed 仅当整体 Inactive 且冷却已过，归零许可才为 true。
	ScaleToZeroAllowed bool
	// Reason 人类可读的裁决理由，便于事件/审计日志。
	Reason string
}

// Machine 是带冷却窗口与连续 Inactive 记忆的弹性缩放状态机。
//
// 状态转移契约：
//
//   - PhaseActive：立即清除 Inactive 连续段与冷却计时；0 副本时冷启动到
//     ActivationFloor（IdleReplicaCount 优先，否则 MinReplicaCount，至少 1），
//     其余按聚合数值目标扩容/调整；激活相位永不裁决归零。
//   - PhaseInactive：维护连续 Inactive 段起点（任意 Active 观测都会重置）；
//     数值通道存在正期望时按数值调整；数值为零时，只有越过 CooldownPeriod
//     截止点才允许目标为 0，否则缩到 ProtectedFloor（Idle/Min）或保持当前，
//     形成冷却窗防抖。
//   - PhaseUnknown（全部信号被 ignore 且无有效 Scaler）：冻结冷却计时并保持
//     当前副本，避免采样全失时盲目缩容。
//
// Machine 非并发安全，预期由单个调度循环串行调用 Reconcile。
type Machine struct {
	cfg Config
	gov *downscaleGovernor

	inactiveSince time.Time
	lastActiveAt  time.Time
	inactivePolls int
	totalPolls    int
}

// NewMachine 校验配置并构造状态机。
func NewMachine(cfg Config) (*Machine, error) {
	normalized, err := cfg.normalize()
	if err != nil {
		return nil, err
	}
	return &Machine{
		cfg: normalized,
		gov: newDownscaleGovernor(normalized),
	}, nil
}

// Config 返回规范化后的配置。
func (m *Machine) Config() Config { return m.cfg }

// PollCount 返回累计裁决轮数。
func (m *Machine) PollCount() int { return m.totalPolls }

// InactiveStreak 返回当前连续 Inactive 段起点与连续轮询数（观测/测试用）。
func (m *Machine) InactiveStreak() (since time.Time, polls int) {
	return m.inactiveSince, m.inactivePolls
}

// LastActiveAt 返回最近一次 Active 相位观测时间。
func (m *Machine) LastActiveAt() time.Time { return m.lastActiveAt }

// Reconcile 执行一次“采样结果 -> 聚合裁决 -> 冷却/防抖门 -> 缩容治理 -> 目标副本”
// 的状态转移，返回本轮 Decision。
func (m *Machine) Reconcile(input ReconcileInput) Decision {
	now := input.Now
	current := clampInt(input.CurrentReplicas, 0, m.cfg.MaxReplicaCount)
	agg := Aggregate(m.cfg, input.Results)
	m.totalPolls++

	dec := Decision{
		Now:             now,
		CurrentReplicas: current,
		Phase:           agg.Phase,
		Aggregation:     agg,
	}

	switch agg.Phase {
	case PhaseActive:
		// 任意激活信号都会打断 Inactive 连续段，冷却计时重新开始。
		m.inactiveSince = time.Time{}
		m.inactivePolls = 0
		m.lastActiveAt = now
	case PhaseInactive:
		if m.inactiveSince.IsZero() {
			m.inactiveSince = now
		}
		m.inactivePolls++
	case PhaseUnknown:
		// 无有效信号：冻结 streak，不重置也不推进，Fail-Safe 保持。
	}

	if !m.inactiveSince.IsZero() {
		dec.InactiveSince = m.inactiveSince
		dec.CooldownDeadline = m.inactiveSince.Add(m.cfg.CooldownPeriod)
		dec.CooldownElapsed = !now.Before(dec.CooldownDeadline)
	}
	dec.ScaleToZeroAllowed = agg.Phase == PhaseInactive && dec.CooldownElapsed

	want, reason := m.resolveWant(agg, current, dec.CooldownElapsed)
	dec.WantedReplicas = want
	dec.Reason = reason

	target, step := m.applyDownscaleGovernance(now, current, want)
	dec.TargetReplicas = target
	dec.AppliedDownStep = step

	switch {
	case target > current:
		if current == 0 {
			dec.Action = ActionActivate
		} else {
			dec.Action = ActionScaleUp
		}
	case target < current:
		dec.Action = ActionScaleDown
	default:
		dec.Action = ActionHold
	}
	return dec
}

func (m *Machine) resolveWant(agg Aggregation, current int, cooldownElapsed bool) (int, string) {
	cfg := m.cfg
	switch agg.Phase {
	case PhaseActive:
		want := clampInt(agg.DesiredRaw, cfg.MinReplicaCount, cfg.MaxReplicaCount)
		// 激活相位禁止归零：即使某路 Active 样本的数值为 0，也至少保留 1 副本。
		if want < 1 {
			want = 1
		}
		if current == 0 {
			if floor := cfg.ActivationFloor(); want < floor {
				want = floor
			}
			return want, "active signal: zero-to-one activation to Idle/Min floor"
		}
		return want, "active signal: ceil(Value/TargetValue) aggregate"

	case PhaseInactive:
		metricWant := clampInt(agg.DesiredRaw, 0, cfg.MaxReplicaCount)
		if metricWant > 0 {
			// 数值通道独立生效：Inactive 布尔只锁定归零，不抹掉残余指标需求；
			// 非零目标仍受 MinReplicaCount 下限保护。
			return clampInt(metricWant, cfg.MinReplicaCount, cfg.MaxReplicaCount),
				"inactive phase with residual metric: numeric target"
		}
		if cooldownElapsed {
			return 0, "all scalers continuously inactive past CooldownPeriod: scale-to-zero permitted"
		}
		if floor := cfg.ProtectedFloor(); floor > 0 {
			return floor, "cooldown window: drain to protected Idle/Min floor while zero is gated"
		}
		// Min=0 且未配置 Idle：冷却窗内保持当前副本，把归零抖动抑制到截止点之后。
		return current, "cooldown window active: scale-to-zero debounced, hold current"

	case PhaseUnknown:
		return current, "no usable scaler signal after fallback policy: hold to avoid blind scale-down"

	default:
		return current, "unknown phase: hold current replicas"
	}
}

func (m *Machine) applyDownscaleGovernance(now time.Time, current, want int) (int, int) {
	if want >= current {
		return want, 0
	}
	requested := current - want
	allowed := m.gov.allow(now, requested)
	if allowed > requested {
		allowed = requested
	}
	if allowed > 0 {
		m.gov.commit(allowed)
	}
	return current - allowed, allowed
}
