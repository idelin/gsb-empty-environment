package scaling

import (
	"context"
	"fmt"
	"sync"
)

// Scaler 是一路外部异构 Scaler（消息队列积压深度、时序指标均值等）的抽象。
// 实现方应在单次 Poll 中返回采样；采样缺失/失败返回 error，由聚合层按
// FallbackPolicy 处置。
type Scaler interface {
	Name() string
	Poll(ctx context.Context) (Sample, error)
}

// FuncScaler 把命名轮询函数适配为 Scaler。
type FuncScaler struct {
	// ScalerName 该 Scaler 的名称。
	ScalerName string
	// PollFunc 实际采样函数。
	PollFunc func(ctx context.Context) (Sample, error)
}

// Name 实现 Scaler。
func (s *FuncScaler) Name() string { return s.ScalerName }

// Poll 实现 Scaler。
func (s *FuncScaler) Poll(ctx context.Context) (Sample, error) {
	return s.PollFunc(ctx)
}

// PollAll 并发轮询全部 Scaler，按输入顺序返回 Result 切片。
//
// 单路 Scaler 的 error 乃至 panic 都会被捕获为对应下标的 Error Result，
// 不影响其余 Scaler——这是“多 Scaler 半失效”场景的采集层保障。
func PollAll(ctx context.Context, scalers []Scaler) []Result {
	results := make([]Result, len(scalers))
	var wg sync.WaitGroup

	for index, scaler := range scalers {
		wg.Add(1)
		go func(index int, scaler Scaler) {
			defer wg.Done()
			defer func() {
				if recovered := recover(); recovered != nil {
					results[index] = Result{
						Sample: Sample{Name: scaler.Name()},
						Err:    fmt.Errorf("scaling: scaler %q poll panicked: %v", scaler.Name(), recovered),
					}
				}
			}()

			sample, err := scaler.Poll(ctx)
			if sample.Name == "" {
				sample.Name = scaler.Name()
			}
			results[index] = Result{Sample: sample, Err: err}
		}(index, scaler)
	}

	wg.Wait()
	return results
}
