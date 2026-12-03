package descheduler

// Plan builds a dry-run eviction plan from a cluster snapshot.
//
// Plan is stateless: it prevents duplicate selection within the same call,
// but it cannot apply cross-cycle cooldowns. Use Planner for periodic
// rebalancing loops that need eviction debouncing.
func Plan(cluster Cluster, config Config) (Result, error) {
	if zeroConfig(config) {
		config = DefaultConfig()
	}
	if err := validateCluster(cluster); err != nil {
		return Result{}, err
	}
	if err := validateConfig(config); err != nil {
		return Result{}, err
	}
	engine := newEngine(cluster, config, nil)
	return runEngine(engine)
}

// BuildPlan is an alias for Plan.
func BuildPlan(cluster Cluster, config Config) (Result, error) {
	return Plan(cluster, config)
}

// Planner retains eviction history between cycles so a pod cannot be
// selected repeatedly while a previous eviction is still settling.
type Planner struct {
	config Config
	cycle  int
	last   map[string]int
}

// NewPlanner creates a stateful planner.
func NewPlanner(config Config) *Planner {
	if zeroConfig(config) {
		config = DefaultConfig()
	}
	return &Planner{
		config: config,
		last:   make(map[string]int),
	}
}

// Cycle returns the number of plans built so far.
func (p *Planner) Cycle() int {
	return p.cycle
}

// Reset clears cooldown history and the cycle counter.
func (p *Planner) Reset() {
	p.cycle = 0
	p.last = make(map[string]int)
}

// Config returns the planner's configuration.
func (p *Planner) Config() Config {
	return p.config
}

// Plan builds the next periodic plan.
func (p *Planner) Plan(cluster Cluster) (Result, error) {
	if err := validateCluster(cluster); err != nil {
		return Result{}, err
	}
	if err := validateConfig(p.config); err != nil {
		return Result{}, err
	}

	nextCycle := p.cycle + 1
	cooldown := p.config.CooldownCycles
	blockedByCooldown := func(pod *podState) bool {
		if cooldown <= 0 {
			return false
		}
		last, ok := p.last[pod.id]
		if !ok {
			return false
		}
		return nextCycle-last <= cooldown
	}

	engine := newEngine(cluster, p.config, blockedByCooldown)
	result, err := runEngine(engine)
	if err != nil {
		return Result{}, err
	}
	p.cycle = nextCycle
	for _, eviction := range result.Evictions {
		key := eviction.PodUID
		if key == "" {
			key = eviction.Namespace + "/" + eviction.PodName
		}
		p.last[key] = nextCycle
	}
	return result, nil
}

func runEngine(engine *engine) (Result, error) {
	if len(engine.order) == 0 {
		engine.warning("no descheduling strategies enabled")
		return engine.result, nil
	}

	executed := 0
	for _, strategy := range engine.order {
		if !strategyEnabled(engine.cfg, strategy) {
			continue
		}
		executed++
		switch strategy {
		case StrategyNodeTaints:
			engine.runNodeTaints()
		case StrategyTopologySpread:
			engine.runTopologySpread()
		case StrategyLowNodeUtilization:
			engine.runLowNodeUtilization()
		}
	}
	if executed == 0 {
		engine.warning("no descheduling strategies enabled")
	}
	return engine.result, nil
}

// PlanLowNodeUtilization builds a plan using only the low-node-utilization
// strategy.
func PlanLowNodeUtilization(cluster Cluster, config LowNodeUtilizationConfig) (Result, error) {
	if !config.Enabled {
		return Result{}, nil
	}
	cfg := Config{LowNodeUtilization: config}
	cfg.StrategyOrder = []Strategy{StrategyLowNodeUtilization}
	return Plan(cluster, cfg)
}

// PlanNodeTaintViolations builds a plan using only taint-violation
// evictions.
func PlanNodeTaintViolations(cluster Cluster) (Result, error) {
	return Plan(cluster, Config{
		NodeTaints:    NodeTaintConfig{Enabled: true},
		StrategyOrder: []Strategy{StrategyNodeTaints},
	})
}

// PlanTopologySpreadViolations builds a plan using only topology-spread
// evictions.
func PlanTopologySpreadViolations(cluster Cluster) (Result, error) {
	return Plan(cluster, Config{
		TopologySpread: TopologySpreadConfig{Enabled: true},
		StrategyOrder:  []Strategy{StrategyTopologySpread},
	})
}

func zeroConfig(config Config) bool {
	// Slices are intentionally excluded: an explicit strategy order is not
	// a zero configuration.
	return !config.LowNodeUtilization.Enabled &&
		!config.NodeTaints.Enabled &&
		!config.TopologySpread.Enabled &&
		!config.RemovePodsViolatingNodeTaints &&
		!config.RemovePodsViolatingTopologySpreadConstraint &&
		config.Limits == (EvictionLimits{}) &&
		config.CriticalPriority == 0 &&
		len(config.StrategyOrder) == 0 &&
		config.CooldownCycles == 0 &&
		config.LowNodeUtilization.LowThresholds == (ResourceThresholds{}) &&
		config.LowNodeUtilization.HighThresholds == (ResourceThresholds{}) &&
		config.NodeTaints.IncludePreferNoSchedule == false &&
		config.TopologySpread.IncludeSoftConstraints == false
}
