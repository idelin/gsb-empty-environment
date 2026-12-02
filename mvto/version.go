package mvto

// version is one entry in a key's version chain. Versions are immutable in
// WTS order but value, committed, RTS, and readers are guarded by DB.mu.
type version struct {
	wts       Timestamp
	rts       Timestamp
	value     any
	writer    *Transaction
	committed bool

	// readers retains the transactions that read this version. The map is
	// used to recompute RTS when a reader aborts. Committed readers are
	// retained until garbage collection because an older active transaction
	// may still be considering a late write.
	readers map[*Transaction]Timestamp
}

func (v *version) addReader(t *Transaction) {
	if v.readers == nil {
		v.readers = make(map[*Transaction]Timestamp)
	}
	v.readers[t] = t.ts
	if t.ts > v.rts {
		v.rts = t.ts
	}
}

func (v *version) removeReader(t *Transaction) {
	if v.readers == nil {
		return
	}
	delete(v.readers, t)
	v.recomputeRTS()
}

func (v *version) recomputeRTS() {
	var rts Timestamp
	for _, ts := range v.readers {
		if ts > rts {
			rts = ts
		}
	}
	v.rts = rts
}

func (v *version) purgeReadersBefore(watermark Timestamp) {
	if len(v.readers) == 0 {
		return
	}
	for t, ts := range v.readers {
		if ts < watermark && t.state != StatusActive && t.state != StatusWaiting {
			delete(v.readers, t)
		}
	}
}

func (v *version) info() VersionInfo {
	return VersionInfo{
		WTS:       v.wts,
		RTS:       v.rts,
		Writer:    v.writer.id,
		Committed: v.committed,
		Value:     v.value,
	}
}
