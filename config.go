package igmpv3

import "time"

// Config controls timers and querier behavior. A zero-valued duration or count
// selects the RFC 3376 default. See DefaultConfig.
type Config struct {
	// RobustnessVariable is the RFC robustness variable.
	RobustnessVariable int

	QueryInterval           time.Duration
	QueryResponseInterval   time.Duration
	GroupMembershipInterval time.Duration

	LastMemberQueryInterval time.Duration
	LastMemberQueryCount    int
	LastMemberQueryTime     time.Duration

	StartupQueryInterval time.Duration
	StartupQueryCount    int

	OtherQuerierPresentTimeout        time.Duration
	OlderVersionQuerierPresentTimeout time.Duration
	OlderVersionHostPresentTimeout    time.Duration

	// RouterAddress is the IPv4 address of this interface. It is used for
	// querier election. If invalid, the router cannot compare addresses and
	// treats any heard querier as more senior.
	RouterAddress Source

	// LocalAddress is accepted as an alias for RouterAddress.
	LocalAddress Source
}

// DefaultConfig returns RFC 3376 default timer values.
func DefaultConfig() Config {
	return Config{
		RobustnessVariable:                2,
		QueryInterval:                     125 * time.Second,
		QueryResponseInterval:             10 * time.Second,
		GroupMembershipInterval:           260 * time.Second,
		LastMemberQueryInterval:           time.Second,
		LastMemberQueryCount:              2,
		LastMemberQueryTime:               2 * time.Second,
		StartupQueryInterval:              31250 * time.Millisecond,
		StartupQueryCount:                 2,
		OtherQuerierPresentTimeout:        260 * time.Second,
		OlderVersionQuerierPresentTimeout: 260 * time.Second,
		OlderVersionHostPresentTimeout:    260 * time.Second,
	}
}

func (c Config) normalized() Config {
	def := DefaultConfig()
	if c.RobustnessVariable <= 0 {
		c.RobustnessVariable = def.RobustnessVariable
	}
	if c.QueryInterval <= 0 {
		c.QueryInterval = def.QueryInterval
	}
	if c.QueryResponseInterval <= 0 {
		c.QueryResponseInterval = def.QueryResponseInterval
	}
	if c.GroupMembershipInterval <= 0 ||
		(c.GroupMembershipInterval == def.GroupMembershipInterval &&
			(c.RobustnessVariable != def.RobustnessVariable ||
				c.QueryInterval != def.QueryInterval ||
				c.QueryResponseInterval != def.QueryResponseInterval)) {
		c.GroupMembershipInterval = time.Duration(c.RobustnessVariable)*c.QueryInterval + c.QueryResponseInterval
	}
	if c.LastMemberQueryInterval <= 0 {
		c.LastMemberQueryInterval = def.LastMemberQueryInterval
	}
	if c.LastMemberQueryCount <= 0 ||
		(c.LastMemberQueryCount == def.LastMemberQueryCount && c.RobustnessVariable != def.RobustnessVariable) {
		c.LastMemberQueryCount = c.RobustnessVariable
	}
	if c.LastMemberQueryTime <= 0 ||
		(c.LastMemberQueryTime == def.LastMemberQueryTime &&
			(c.LastMemberQueryCount != def.LastMemberQueryCount ||
				c.LastMemberQueryInterval != def.LastMemberQueryInterval)) {
		c.LastMemberQueryTime = time.Duration(c.LastMemberQueryCount) * c.LastMemberQueryInterval
	}
	if c.StartupQueryInterval <= 0 ||
		(c.StartupQueryInterval == def.StartupQueryInterval && c.QueryInterval != def.QueryInterval) {
		c.StartupQueryInterval = c.QueryInterval / 4
	}
	if c.StartupQueryCount <= 0 ||
		(c.StartupQueryCount == def.StartupQueryCount && c.RobustnessVariable != def.RobustnessVariable) {
		c.StartupQueryCount = c.RobustnessVariable
	}
	if c.OtherQuerierPresentTimeout <= 0 ||
		(c.OtherQuerierPresentTimeout == def.OtherQuerierPresentTimeout &&
			(c.RobustnessVariable != def.RobustnessVariable ||
				c.QueryInterval != def.QueryInterval ||
				c.QueryResponseInterval != def.QueryResponseInterval)) {
		c.OtherQuerierPresentTimeout = time.Duration(c.RobustnessVariable)*c.QueryInterval + c.QueryResponseInterval
	}
	if c.OlderVersionQuerierPresentTimeout <= 0 ||
		(c.OlderVersionQuerierPresentTimeout == def.OlderVersionQuerierPresentTimeout &&
			c.OtherQuerierPresentTimeout != def.OtherQuerierPresentTimeout) {
		c.OlderVersionQuerierPresentTimeout = c.OtherQuerierPresentTimeout
	}
	if c.OlderVersionHostPresentTimeout <= 0 ||
		(c.OlderVersionHostPresentTimeout == def.OlderVersionHostPresentTimeout &&
			c.GroupMembershipInterval != def.GroupMembershipInterval) {
		c.OlderVersionHostPresentTimeout = c.GroupMembershipInterval
	}
	if !c.RouterAddress.IsValid() {
		c.RouterAddress = c.LocalAddress
	}
	return c
}
