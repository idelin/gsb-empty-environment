package scaling

import (
	"math"
	"time"
)

// downscaleGovernor 同时实施两类缩容治理：
//
//   - 单轮步幅钳位 MaxScaleDownStep：一次裁决最多缩掉 step 个副本；
//   - Scale-to-Zero 速率限制 ScaleDownRate（副本/秒）：令牌桶按时间回填，
//     桶容量取 step（若配置），否则取 MaxReplicaCount 作为初始突发。
//
// 该类型不是并发安全的，由单个状态机循环驱动。
type downscaleGovernor struct {
	step   int
	rate   float64
	burst  float64
	tokens float64
	last   time.Time
	primed bool
}

func newDownscaleGovernor(cfg Config) *downscaleGovernor {
	burst := float64(cfg.MaxScaleDownStep)
	if burst <= 0 {
		burst = float64(maxInt(cfg.MaxReplicaCount, 1))
	}
	return &downscaleGovernor{
		step:  cfg.MaxScaleDownStep,
		rate:  cfg.ScaleDownRate,
		burst: burst,
	}
}

// allow 返回本轮在 requested 基础上最多允许缩掉的副本数。
func (g *downscaleGovernor) allow(now time.Time, requested int) int {
	if requested <= 0 {
		return 0
	}
	allowed := requested
	if g.step > 0 && allowed > g.step {
		allowed = g.step
	}
	if g.rate > 0 {
		if !g.primed {
			g.tokens = g.burst
			g.last = now
			g.primed = true
		} else if elapsed := now.Sub(g.last).Seconds(); elapsed > 0 {
			g.tokens = math.Min(g.burst, g.tokens+g.rate*elapsed)
			g.last = now
		}
		budget := int(math.Floor(g.tokens))
		if budget < 0 {
			budget = 0
		}
		if allowed > budget {
			allowed = budget
		}
	}
	if allowed < 0 {
		return 0
	}
	return allowed
}

// commit 在裁决实际缩量 decreased 后扣减速率令牌。
func (g *downscaleGovernor) commit(decreased int) {
	if g.rate > 0 && decreased > 0 {
		g.tokens -= float64(decreased)
		if g.tokens < 0 {
			g.tokens = 0
		}
	}
}
