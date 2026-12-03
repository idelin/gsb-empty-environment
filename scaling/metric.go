package scaling

import "math"

// Status 是单个 Scaler 单次采样的三态相位。
type Status string

const (
	// StatusActive 采样成功且 IsActive=true：存在需要承载的负载。
	StatusActive Status = "Active"
	// StatusInactive 采样成功但 IsActive=false：当前无激活事件。
	StatusInactive Status = "Inactive"
	// StatusError 采样缺失/失败或 targetValue 非法，需走回退策略。
	StatusError Status = "Error"
)

// Phase 是多路聚合后的整体裁决相位。
type Phase string

const (
	// PhaseActive 至少一路被采纳的 Scaler 处于 Active（含 max 回退兜底）。
	PhaseActive Phase = "Active"
	// PhaseInactive 存在有效 Scaler 且全部为 Inactive。
	PhaseInactive Phase = "Inactive"
	// PhaseUnknown 没有任何可采纳信号（全部 Error 且策略为 ignore，或零 Scaler）。
	PhaseUnknown Phase = "Unknown"
)

// Sample 是一个异构 Scaler 的一次成功采样结果。
type Sample struct {
	// Name Scaler 名称，例如 queue-depth、cpu-avg。
	Name string
	// IsActive 激活相位布尔：决定是否允许 Scale-to-Zero，与数值计算分离。
	IsActive bool
	// Value 真实指标数值，例如消息队列积压深度、时序指标均值（非负）。
	Value float64
	// TargetValue 单个副本的目标承载量（KEDA targetValue），必须 > 0。
	TargetValue float64
}

// Result 是一个 Scaler 的一次轮询结果；Err 非空即 Error 相位。
type Result struct {
	Sample Sample
	Err    error
}

// Contribution 记录单个 Scaler 在聚合裁决中的贡献与回退处置。
type Contribution struct {
	Name        string
	Status      Status
	Active      bool
	Desired     int
	Ignored     bool
	FallbackMax bool
	Err         error
}

// Aggregation 是多路 Scaler 的聚合裁决结果。
type Aggregation struct {
	// Phase 整体相位。
	Phase Phase
	// Active 激活相位裁决：是否存在被采纳的 Active 信号。
	Active bool
	// DesiredRaw 数值通道聚合结果：各被采纳 Scaler 的 ceil(Value/TargetValue)
	// 取最大值（FallbackMax 的错误 Scaler 贡献 MaxReplicaCount），尚未钳位。
	DesiredRaw int
	// Contributions 每路 Scaler 的明细，顺序与输入 Results 一致。
	Contributions []Contribution
	// HealthyCount 采样成功且 targetValue 合法的 Scaler 数。
	HealthyCount int
	// ErrorCount 进入 Error 相位的 Scaler 数。
	ErrorCount int
	// IgnoredErrors 被 ignore 策略丢弃的错误 Scaler 数。
	IgnoredErrors int
	// MaxFallback 被 max 策略兜底为 MaxReplicaCount 的 Scaler 名称。
	MaxFallback []string
}

// CeilRatio 返回 ceil(value/target)。
// target<=0、value<=0 或非有限值时返回 0；超大比值钳到 math.MaxInt32，
// 避免浮点到整型转换在越界时的实现相关行为。
func CeilRatio(value, target float64) int {
	if target <= 0 || value <= 0 || math.IsNaN(value) || math.IsNaN(target) {
		return 0
	}
	ratio := math.Ceil(value / target)
	if math.IsInf(ratio, 0) || ratio >= float64(math.MaxInt32) {
		return math.MaxInt32
	}
	if ratio < 0 {
		return 0
	}
	return int(ratio)
}

// Aggregate 按 cfg.Fallback 聚合多路 Scaler 结果。
//
// 激活通道（决定归零许可）：任一被采纳贡献 Active 则整体 Active；否则在存在
// 有效贡献时为 Inactive；全部错误且被 ignore 时为 Unknown。
//
// 数值通道（决定期望副本）：DesiredRaw 取所有被采纳贡献的向上取整比值最大值，
// 不因 IsActive=false 而丢弃该 Scaler 的真实数值，体现两条通道的严格分离。
func Aggregate(cfg Config, results []Result) Aggregation {
	policy := cfg.Fallback
	if policy == "" {
		policy = FallbackIgnore
	}
	agg := Aggregation{Phase: PhaseUnknown}
	adopted := 0

	for _, result := range results {
		contrib := Contribution{Name: result.Sample.Name}

		switch {
		case result.Err != nil:
			contrib.Status = StatusError
			contrib.Err = result.Err
			agg.ErrorCount++
		case result.Sample.TargetValue <= 0:
			contrib.Status = StatusError
			contrib.Err = ErrInvalidTarget
			agg.ErrorCount++
		default:
			if result.Sample.IsActive {
				contrib.Status = StatusActive
			} else {
				contrib.Status = StatusInactive
			}
			contrib.Active = result.Sample.IsActive
			contrib.Desired = CeilRatio(result.Sample.Value, result.Sample.TargetValue)
			agg.HealthyCount++
		}

		if contrib.Status == StatusError {
			switch policy {
			case FallbackMax:
				contrib.Active = true
				contrib.Desired = cfg.MaxReplicaCount
				contrib.FallbackMax = true
				agg.MaxFallback = append(agg.MaxFallback, contrib.Name)
			default:
				contrib.Ignored = true
				agg.IgnoredErrors++
				agg.Contributions = append(agg.Contributions, contrib)
				continue
			}
		}

		adopted++
		if contrib.Desired > agg.DesiredRaw {
			agg.DesiredRaw = contrib.Desired
		}
		if contrib.Active {
			agg.Active = true
		}
		agg.Contributions = append(agg.Contributions, contrib)
	}

	switch {
	case agg.Active:
		agg.Phase = PhaseActive
	case adopted > 0:
		agg.Phase = PhaseInactive
	default:
		agg.Phase = PhaseUnknown
	}
	return agg
}
