package scaling

import (
	"context"
	"time"
)

// Applier 由事件驱动调度面实现，把裁决出的目标副本数下发给工作负载
// （Deployment/StatefulSet 扩缩容；ScaledJob 场景可在内部转换为起跑配额）。
type Applier interface {
	Apply(ctx context.Context, targetReplicas int) error
}

// ApplierFunc 把函数适配为 Applier。
type ApplierFunc func(ctx context.Context, targetReplicas int) error

// Apply 实现 Applier。
func (f ApplierFunc) Apply(ctx context.Context, targetReplicas int) error {
	return f(ctx, targetReplicas)
}

// Engine 串联 PollAll（并发采集）-> Machine.Reconcile（裁决状态机）->
// Applier（下发），是可直接嵌入调度面的薄编排层。时间由 Tick 的 now 注入。
type Engine struct {
	machine *Machine
	scalers []Scaler
	applier Applier
	gate    *PollGate
}

// NewEngine 构造编排引擎并校验配置。applier 可为 nil（仅裁决不下发）。
func NewEngine(cfg Config, scalers []Scaler, applier Applier) (*Engine, error) {
	machine, err := NewMachine(cfg)
	if err != nil {
		return nil, err
	}
	return &Engine{
		machine: machine,
		scalers: scalers,
		applier: applier,
		gate:    NewPollGate(machine.Config().PollingInterval),
	}, nil
}

// Machine 返回内部状态机，便于读取冷却 streak 等观测状态。
func (e *Engine) Machine() *Machine { return e.machine }

// Gate 返回 PollingInterval 节拍门，调度循环可在 Tick 前调用 Gate().Due(now)。
func (e *Engine) Gate() *PollGate { return e.gate }

// Tick 执行一次完整节拍：并发采集所有 Scaler、裁决、可选下发目标副本数。
// 返回本轮 Decision 与原始 Results；Applier 返回错误时同时返回该错误。
func (e *Engine) Tick(ctx context.Context, now time.Time, currentReplicas int) (Decision, []Result, error) {
	results := PollAll(ctx, e.scalers)
	decision := e.machine.Reconcile(ReconcileInput{
		Now:             now,
		CurrentReplicas: currentReplicas,
		Results:         results,
	})
	if e.applier != nil {
		if err := e.applier.Apply(ctx, decision.TargetReplicas); err != nil {
			return decision, results, err
		}
	}
	return decision, results, nil
}
