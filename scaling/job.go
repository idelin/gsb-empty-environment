package scaling

import (
	"fmt"
	"math"
)

// JobQuotaInput 是 ScaledJob 单轮批处理并行配额算术的输入。
type JobQuotaInput struct {
	// QueueDepth 待处理消息/任务积压深度（多路聚合后的真实数值）。
	QueueDepth float64
	// TargetLength 单个 Job 目标处理的队列长度（targetValue），必须 > 0。
	TargetLength float64
	// MaxJobs ScaledJob maxReplicaCount：并行 Job 数硬上限，必须 >= 1。
	MaxJobs int
	// MinJobs 可选最小并行 Job 数（默认 0）。
	MinJobs int
	// Running 集群中当前处于 Running 的 Job 数（来自集群观测）。
	Running int
	// Pending 已创建但尚未进入 Running 的 Job 数（可选，默认 0）；
	// 同样占用并行配额，避免与在途 Job 重复起跑。
	Pending int
}

// JobPlan 是 ScaledJob 一轮的批处理起跑计划。
type JobPlan struct {
	// RawDesired 未钳位的 ceil(QueueDepth/TargetLength)。
	RawDesired int
	// DesiredTotal 钳到 [MinJobs, MaxJobs] 后的总目标并行 Job 数。
	DesiredTotal int
	// Running 输入的 Running 数。
	Running int
	// Pending 输入的 Pending 数。
	Pending int
	// InFlight = Running + Pending，已在集群中占用配额的 Job。
	InFlight int
	// FreeSlots = max(0, MaxJobs-InFlight)，剩余并行槽位。
	FreeSlots int
	// Demand = max(0, DesiredTotal-InFlight)，扣除在途后的缺口。
	Demand int
	// StartCount 本轮应新起跑的 Job 数 = min(Demand, FreeSlots)。
	StartCount int
	// Overshoot = max(0, InFlight-MaxJobs)，集群已超出并行上限的数量。
	Overshoot int
}

// PlanScaledJobs 计算 ScaledJob 单轮批处理并行配额。
//
// 关键算术：期望总 Job 数先由积压深度按 targetValue 向上取整并钳到
// [MinJobs, MaxJobs]；本轮新起跑数必须扣除集群正在运行的 Running（以及
// 已创建的 Pending）作业，并受 MaxJobs 剩余槽位钳位，从而避免重复过量起跑：
//
//	start = min(max(0, clamp(ceil(depth/target), min, max) - Running - Pending),
//	            max(0, maxJobs - Running - Pending))
func PlanScaledJobs(input JobQuotaInput) (JobPlan, error) {
	if input.TargetLength <= 0 || math.IsNaN(input.TargetLength) {
		return JobPlan{}, fmt.Errorf("%w: TargetLength must be > 0", ErrInvalidJobQuota)
	}
	if input.MaxJobs < 1 {
		return JobPlan{}, fmt.Errorf("%w: MaxJobs must be >= 1", ErrInvalidJobQuota)
	}
	if input.MinJobs < 0 || input.MinJobs > input.MaxJobs {
		return JobPlan{}, fmt.Errorf("%w: MinJobs must be within [0, MaxJobs]", ErrInvalidJobQuota)
	}
	if input.Running < 0 || input.Pending < 0 {
		return JobPlan{}, fmt.Errorf("%w: Running/Pending must be >= 0", ErrInvalidJobQuota)
	}
	if input.QueueDepth < 0 || math.IsNaN(input.QueueDepth) {
		return JobPlan{}, fmt.Errorf("%w: QueueDepth must be >= 0", ErrInvalidJobQuota)
	}

	rawDesired := CeilRatio(input.QueueDepth, input.TargetLength)
	desiredTotal := clampInt(rawDesired, input.MinJobs, input.MaxJobs)
	inFlight := input.Running + input.Pending
	freeSlots := maxInt(0, input.MaxJobs-inFlight)
	demand := maxInt(0, desiredTotal-inFlight)
	startCount := minInt(demand, freeSlots)
	overshoot := maxInt(0, inFlight-input.MaxJobs)

	return JobPlan{
		RawDesired:   rawDesired,
		DesiredTotal: desiredTotal,
		Running:      input.Running,
		Pending:      input.Pending,
		InFlight:     inFlight,
		FreeSlots:    freeSlots,
		Demand:       demand,
		StartCount:   startCount,
		Overshoot:    overshoot,
	}, nil
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}
