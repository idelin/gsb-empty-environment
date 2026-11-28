package lacp

// partnerSyncOK reports whether the peer's Partner TLV reflects us as
// synchronized with matching Actor identity. This is the unidirectional-fault
// guard: a false result must immediately stop distribution.
func (p *Port) partnerSyncOK() bool {
	if !p.partnerValid || p.rx != RXCurrent {
		return false
	}
	view := p.partnerView
	if view.SystemPriority != p.group.cfg.SystemPriority {
		return false
	}
	if view.System != p.group.cfg.System {
		return false
	}
	if view.Key != p.group.cfg.AdminKey {
		return false
	}
	if view.PortNumber != p.cfg.Number {
		return false
	}
	return view.State.Has(StateSync)
}

func (p *Port) runMUX() {
	// actorSync mirrors the Selection decision and is only asserted while the
	// partner information is CURRENT.
	p.actorSync = p.selection != SelectionUnselected && p.rx == RXCurrent

	for changed := true; changed; {
		changed = false
		switch p.mux {
		case MUXDetached:
			if p.selection != SelectionUnselected && p.actorSync {
				p.enterMUX(MUXWaiting)
				changed = true
			}
		case MUXWaiting:
			if p.selection == SelectionUnselected || !p.actorSync {
				p.enterMUX(MUXDetached)
				changed = true
				break
			}
			if p.group.now >= p.waitWhile {
				p.enterMUX(MUXAttached)
				changed = true
			}
		case MUXAttached:
			switch {
			case p.selection == SelectionUnselected || !p.actorSync:
				p.enterMUX(MUXDetached)
				changed = true
			// Unidirectional black-hole guard: the peer considers us
			// unsynchronized, so distribution stays shut.
			case !p.partnerSyncOK():
				// Remain ATTACHED, Collecting/Distributing both false.
			case p.selection == SelectionSelected:
				p.enterMUX(MUXCollectingDistributing)
				changed = true
			}
		case MUXCollectingDistributing:
			switch {
			case p.selection == SelectionUnselected || !p.actorSync:
				p.enterMUX(MUXDetached)
				changed = true
			case p.selection == SelectionStandby || !p.partnerSyncOK():
				// Demote standby ports and instantly close the one-way fault.
				p.enterMUX(MUXAttached)
				changed = true
			}
		}
	}
}

func (p *Port) enterMUX(next MUXState) {
	p.mux = next
	switch next {
	case MUXDetached:
		p.actorSync = false
		p.collecting = false
		p.distributing = false
		p.waitWhile = 0
	case MUXWaiting:
		p.actorSync = true
		p.collecting = false
		p.distributing = false
		p.waitWhile = p.group.now + AggregateWaitTime
	case MUXAttached:
		p.actorSync = true
		p.collecting = false
		p.distributing = false
		p.waitWhile = 0
	case MUXCollectingDistributing:
		p.actorSync = true
		p.collecting = true
		p.distributing = true
		p.waitWhile = 0
	}
	p.ntt = true
	if p.group.cfg.OnMUXChange != nil {
		p.group.cfg.OnMUXChange(p.cfg.Number, next)
	}
}
