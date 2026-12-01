package gcra

import (
	"fmt"
	"time"
)

// ClusterFallbackConfig divides a central GCRA emission interval into
// nodeCount conservative time shares. Every node receives interval
// central.EmissionInterval*nodeCount. Therefore the sum of the nodes'
// sustained fallback rates is at most the central rate, while the total
// instantaneous fallback burst is nodeCount*burstTokens.
func ClusterFallbackConfig(central Config, nodeCount int, burstTokens int64) (Config, error) {
	if err := central.Validate(); err != nil {
		return Config{}, err
	}
	if nodeCount <= 0 {
		return Config{}, fmt.Errorf("%w: node count must be positive", ErrInvalidConfig)
	}
	if burstTokens < 1 {
		return Config{}, fmt.Errorf("%w: fallback burst tokens must be at least 1", ErrInvalidConfig)
	}
	intervalNanos, ok := checkedMultiply(int64(central.EmissionInterval), int64(nodeCount))
	if !ok {
		return Config{}, fmt.Errorf("%w: fallback interval", ErrOverflow)
	}
	return ConfigFromBurstTokens(time.Duration(intervalNanos), burstTokens)
}
