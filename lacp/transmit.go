package lacp

import "time"

// txAllowed implements a rolling one-second window allowing at most
// maxTXPerSecond LACPDUs on a port.
func (p *Port) txAllowed(now time.Duration) bool {
	cutoff := now - time.Second
	kept := p.txWindow[:0]
	for _, t := range p.txWindow {
		if t > cutoff {
			kept = append(kept, t)
		}
	}
	p.txWindow = kept
	if len(p.txWindow) >= maxTXPerSecond {
		return false
	}
	p.txWindow = append(p.txWindow, now)
	return true
}

func (p *Port) tryTransmit() {
	if !p.ntt {
		return
	}
	if !p.enabled || p.lacpDisabled {
		p.ntt = false
		return
	}
	// Passive actors stay silent until they hear a partner.
	if !p.group.cfg.Active && !p.partnerValid {
		return
	}
	if !p.txAllowed(p.group.now) {
		p.stats.TXRateLimited++
		return // NTT stays asserted; serviced on the next evaluation.
	}

	frame, err := p.buildPDU().MarshalBinary()
	if err != nil {
		return
	}
	p.ntt = false
	if p.periodic == PeriodicTX {
		p.choosePeriodic()
	}
	p.stats.PDUsTransmitted++
	if p.group.cfg.OnTransmit != nil {
		p.group.cfg.OnTransmit(p.cfg.Number, frame)
	}
}

func (p *Port) buildPDU() *LACPDU {
	cfg := p.group.cfg
	state := State(0)
	if cfg.Active {
		state |= StateActivity
	}
	if cfg.ShortTimeout {
		state |= StateTimeout
	}
	state |= StateAggregation
	if p.actorSync {
		state |= StateSync
	}
	if p.collecting {
		state |= StateCollecting
	}
	if p.distributing {
		state |= StateDistributing
	}
	if p.rx == RXDefaulted {
		state |= StateDefaulted
	}
	if p.rx == RXExpired {
		state |= StateExpired
	}

	actor := InfoTLV{
		SystemPriority: cfg.SystemPriority,
		System:         cfg.System,
		Key:            cfg.AdminKey,
		PortPriority:   p.cfg.Priority,
		PortNumber:     p.cfg.Number,
		State:          state,
	}

	partner := InfoTLV{}
	if p.partnerValid {
		partner = p.partner
	}

	return &LACPDU{
		Actor:             actor,
		Partner:           partner,
		CollectorMaxDelay: cfg.CollectorMaxDelay,
	}
}
