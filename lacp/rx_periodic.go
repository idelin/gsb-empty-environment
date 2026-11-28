package lacp

// Receive (RX) machine.

func (p *Port) enterRX(next RXState) {
	p.rx = next
	switch next {
	case RXInitialize, RXPortDisabled, RXLACPDisabled, RXDefaulted:
		p.partnerValid = false
		p.currentWhile = 0
	case RXExpired:
		p.currentWhile = p.group.now + ExpiredTimeoutTime
	case RXCurrent:
		// current_while is (re)armed on each valid PDU.
	}
	p.ntt = true
}

func (p *Port) runRX() {
	if !p.enabled {
		if p.rx != RXPortDisabled {
			p.enterRX(RXPortDisabled)
		}
		return
	}
	if p.lacpDisabled {
		if p.rx != RXLACPDisabled {
			p.enterRX(RXLACPDisabled)
		}
		return
	}

	switch p.rx {
	case RXInitialize, RXPortDisabled, RXLACPDisabled:
		p.enterRX(RXDefaulted)
	case RXExpired:
		if p.currentWhile != 0 && p.group.now >= p.currentWhile {
			p.enterRX(RXDefaulted)
		}
	case RXCurrent:
		if p.currentWhile != 0 && p.group.now >= p.currentWhile {
			p.enterRX(RXExpired)
		}
	case RXDefaulted:
		// Remain until a valid LACPDU arrives.
	}
}

func (p *Port) receivePDU(pdu *LACPDU) {
	p.stats.PDUsReceived++
	if !p.enabled || p.lacpDisabled {
		return
	}
	if p.rx == RXLACPDisabled || p.rx == RXPortDisabled {
		return
	}
	p.partner = pdu.Actor
	p.partnerView = pdu.Partner
	p.partnerValid = true

	// The Actor Timeout bit tells us which timeout the partner expects us to
	// apply to its PDUs: short (3s) or long (90s).
	if pdu.Actor.State.Has(StateTimeout) {
		p.currentWhile = p.group.now + ShortTimeoutTime
	} else {
		p.currentWhile = p.group.now + LongTimeoutTime
	}
	p.enterRX(RXCurrent)
}

// Periodic Transmission machine.

func (p *Port) runPeriodic() {
	switch p.periodic {
	case PeriodicFast:
		if p.group.now >= p.periodicTimer {
			p.periodic = PeriodicTX
			p.ntt = true
			p.periodicTimer = p.group.now + FastPeriodicTime
		}
	case PeriodicSlow:
		if p.group.now >= p.periodicTimer {
			p.periodic = PeriodicTX
			p.ntt = true
			p.periodicTimer = p.group.now + SlowPeriodicTime
		}
	case PeriodicTX:
		p.choosePeriodic()
	case PeriodicNone:
		if p.partnerValid {
			p.choosePeriodic()
		}
	}

	// Re-arm cadence when the partner's timeout preference changes.
	if p.periodic != PeriodicTX && p.partnerValid {
		want := PeriodicSlow
		if p.partner.State.Has(StateTimeout) {
			want = PeriodicFast
		}
		if p.periodic != want {
			p.periodic = want
			if want == PeriodicFast {
				p.periodicTimer = p.group.now + FastPeriodicTime
			} else {
				p.periodicTimer = p.group.now + SlowPeriodicTime
			}
		}
	}
}

func (p *Port) choosePeriodic() {
	if !p.partnerValid {
		p.periodic = PeriodicNone
		return
	}
	if p.partner.State.Has(StateTimeout) {
		p.periodic = PeriodicFast
		p.periodicTimer = p.group.now + FastPeriodicTime
		return
	}
	p.periodic = PeriodicSlow
	p.periodicTimer = p.group.now + SlowPeriodicTime
}
