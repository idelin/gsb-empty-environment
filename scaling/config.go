package scaling

import "time"

// 配置与输入校验哨兵错误。
var (
	// ErrInvalidMaxReplicaCount 表示 MaxReplicaCount 缺失或非正。
	ErrInvalidMaxReplicaCount = errString("scaling: MaxReplicaCount must be >= 1")
	// ErrInvalidMinReplicaCount 表示 MinReplicaCount 为负或超过 MaxReplicaCount。
	ErrInvalidMinReplicaCount = errString("scaling: MinReplicaCount must be within [0, MaxReplicaCount]")
	// ErrInvalidIdleReplicaCount 表示 IdleReplicaCount 超出 [0, MaxReplicaCount]。
	ErrInvalidIdleReplicaCount = errString("scaling: IdleReplicaCount must be within [0, MaxReplicaCount]")
	// ErrInvalidFallback 表示 Fallback 不是 ignore/max。
	ErrInvalidFallback = errString("scaling: Fallback must be FallbackIgnore or FallbackMax")
	// ErrInvalidCooldown 表示 CooldownPeriod 为负。
	ErrInvalidCooldown = errString("scaling: CooldownPeriod must be >= 0")
	// ErrInvalidPolling 表示 PollingInterval 为负。
	ErrInvalidPolling = errString("scaling: PollingInterval must be >= 0")
	// ErrInvalidRate 表示 ScaleDownRate 为负。
	ErrInvalidRate = errString("scaling: ScaleDownRate must be >= 0")
	// ErrInvalidStep 表示 MaxScaleDownStep 为负。
	ErrInvalidStep = errString("scaling: MaxScaleDownStep must be >= 0")
	// ErrInvalidTarget 表示 targetValue 非正，无法计算期望副本数。
	ErrInvalidTarget = errString("scaling: TargetValue must be > 0")
	// ErrInvalidJobQuota 表示 ScaledJob 配额输入不合法。
	ErrInvalidJobQuota = errString("scaling: invalid ScaledJob quota input")
)

type errString string

func (e errString) Error() string { return string(e) }

// FallbackPolicy 定义 Scaler 采样缺失/失败（Error 相位）时的回退策略。
type FallbackPolicy string

const (
	// FallbackIgnore 忽略采样失败的 Scaler，仅依据其余有效 Scaler 裁决；
	// 若所有 Scaler 均不可用，则状态机保持当前副本数（Fail-Safe Hold）。
	FallbackIgnore FallbackPolicy = "ignore"
	// FallbackMax 将失败 Scaler 视同最强激活信号：相位 Active，期望副本按
	// MaxReplicaCount 兜底，防止单次采样缺失导致错误缩容或归零。
	FallbackMax FallbackPolicy = "max"
)

// Config 是弹性触发裁决与缩放状态机的参数集合，字段名与 KEDA 概念对齐。
type Config struct {
	// MinReplicaCount 正常运行带的下限，默认 0（允许 Scale-to-Zero 冷态）。
	MinReplicaCount int
	// MaxReplicaCount 副本数硬上限，必须 >= 1。
	MaxReplicaCount int
	// IdleReplicaCount 可选温备副本数；Zero-to-One 冷启动时优先激活到该基线。
	// nil 表示不启用，冷启动基线回退到 MinReplicaCount（且至少为 1）。
	IdleReplicaCount *int

	// PollingInterval Scaler 轮询节拍间隔，供调度循环/PollGate 去抖使用。
	PollingInterval time.Duration
	// CooldownPeriod 冷却窗口：全部有效 Scaler 连续 Inactive 且持续越过该时长
	// 截止点后，才允许把副本缩回 0。
	CooldownPeriod time.Duration

	// MaxScaleDownStep 单轮裁决最多缩掉的副本数（步幅钳位）；<=0 表示不钳位。
	MaxScaleDownStep int
	// ScaleDownRate 向零缩容的速率上限（副本/秒，令牌桶）；0 表示不限速。
	ScaleDownRate float64

	// Fallback 多路 Scaler 出现 Error 时的回退策略，空值按 FallbackIgnore 处理。
	Fallback FallbackPolicy
}

// DefaultConfig 返回接近 KEDA 默认节拍的配置：30s 轮询、300s 冷却、
// 副本区间 [0,100]、错误忽略策略。
func DefaultConfig() Config {
	return Config{
		MinReplicaCount: 0,
		MaxReplicaCount: 100,
		PollingInterval: 30 * time.Second,
		CooldownPeriod:  300 * time.Second,
		Fallback:        FallbackIgnore,
	}
}

// normalize 校验配置并对零值节拍/策略填充默认值，返回规范化副本。
func (c Config) normalize() (Config, error) {
	if c.MaxReplicaCount <= 0 {
		return c, ErrInvalidMaxReplicaCount
	}
	if c.MinReplicaCount < 0 || c.MinReplicaCount > c.MaxReplicaCount {
		return c, ErrInvalidMinReplicaCount
	}
	if c.IdleReplicaCount != nil {
		idle := *c.IdleReplicaCount
		if idle < 0 || idle > c.MaxReplicaCount {
			return c, ErrInvalidIdleReplicaCount
		}
	}
	if c.PollingInterval < 0 {
		return c, ErrInvalidPolling
	}
	if c.CooldownPeriod < 0 {
		return c, ErrInvalidCooldown
	}
	if c.ScaleDownRate < 0 {
		return c, ErrInvalidRate
	}
	if c.MaxScaleDownStep < 0 {
		return c, ErrInvalidStep
	}
	switch c.Fallback {
	case "", FallbackIgnore:
		c.Fallback = FallbackIgnore
	case FallbackMax:
	default:
		return c, ErrInvalidFallback
	}
	if c.PollingInterval == 0 {
		c.PollingInterval = 30 * time.Second
	}
	return c, nil
}

// ActivationFloor 返回 0 副本冷启动（Zero-to-One）后的激活基线：
// 优先 IdleReplicaCount，否则 MinReplicaCount；结果至少为 1 且不超过上限。
func (c Config) ActivationFloor() int {
	base := c.MinReplicaCount
	if c.IdleReplicaCount != nil {
		base = *c.IdleReplicaCount
	}
	return clampInt(maxInt(base, 1), 1, c.MaxReplicaCount)
}

// ProtectedFloor 返回冷却窗口内“禁止归零”时的保护目标：
// 配置 IdleReplicaCount 时回到温备数，否则回到 MinReplicaCount。
// 可能为 0（未配置正下限），调用方据此决定保持当前副本还是缩到保护基线。
func (c Config) ProtectedFloor() int {
	if c.IdleReplicaCount != nil {
		return clampInt(*c.IdleReplicaCount, 0, c.MaxReplicaCount)
	}
	return clampInt(c.MinReplicaCount, 0, c.MaxReplicaCount)
}

func clampInt(value, low, high int) int {
	if value < low {
		return low
	}
	if value > high {
		return high
	}
	return value
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}
