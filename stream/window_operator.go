package stream

import (
	"bytes"
	"encoding/gob"
	"sort"
)

// windowKeyPrefix namespaces window state inside the KV backend.
var windowKeyPrefix = "window"

func windowKey(key string, w Window) string {
	start := itoa(w.Start)
	end := itoa(w.End)
	return encodeKey(windowKeyPrefix, start, end, key)
}

// processRecord folds one record into its tumbling window or routes it to
// the late side output once the window has been purged. Caller holds op.mu.
func (op *Operator) processRecord(record Record) {
	win := tumblingWindow(record.Timestamp, op.cfg.WindowSize)
	purgeAt := win.End + op.cfg.AllowedLateness
	if op.globalWM >= purgeAt {
		op.output.EmitLate(record)
		return
	}
	key := windowKey(record.Key, win)
	st := op.loadWindowState(key)
	if st == nil {
		st = &windowState{Window: win}
	}
	st.Acc = op.agg.Add(st.Acc, record)
	op.storeWindowState(key, st)
	if st.Fired {
		op.output.EmitWindow(WindowResult{
			Key:       record.Key,
			Window:    win,
			Value:     op.agg.Result(st.Acc),
			Corrected: true,
		})
	}
}

// advanceWindows fires every window whose end has been reached and purges
// windows whose allowed-lateness horizon has passed. Both scans are
// deterministic over KV key order. Caller holds op.mu.
func (op *Operator) advanceWindows(watermark int64) {
	entries := op.state.PrefixSnapshot(encodeKey(windowKeyPrefix))
	type candidate struct {
		key string
		st  *windowState
	}
	var windows []candidate
	for _, entry := range entries {
		st := decodeWindowState(entry.Value)
		windows = append(windows, candidate{key: entry.Key, st: st})
	}
	sort.SliceStable(windows, func(i, j int) bool {
		if windows[i].st.Window.Start != windows[j].st.Window.Start {
			return windows[i].st.Window.Start < windows[j].st.Window.Start
		}
		return windows[i].key < windows[j].key
	})
	for _, c := range windows {
		if !c.st.Fired && watermark >= c.st.Window.End {
			c.st.Fired = true
			op.storeWindowState(c.key, c.st)
			op.emitState(c.key, c.st, false)
		}
	}
	for _, c := range windows {
		purgeAt := c.st.Window.End + op.cfg.AllowedLateness
		// Only windows that have already fired can be purged; an
		// untriggered window must remain reachable for its first firing.
		if c.st.Fired && watermark >= purgeAt {
			op.state.Delete(c.key)
		}
	}
}

func (op *Operator) emitState(key string, st *windowState, corrected bool) {
	recordKey := decodeRecordKey(key)
	op.output.EmitWindow(WindowResult{
		Key:       recordKey,
		Window:    st.Window,
		Value:     op.agg.Result(st.Acc),
		Corrected: corrected,
	})
}

func (op *Operator) loadWindowState(key string) *windowState {
	raw, ok := op.state.Get(key)
	if !ok {
		return nil
	}
	return decodeWindowState(raw)
}

func (op *Operator) storeWindowState(key string, st *windowState) {
	var buf bytes.Buffer
	if err := gob.NewEncoder(&buf).Encode(st); err != nil {
		panic("stream: encode window state: " + err.Error())
	}
	op.state.Set(key, buf.Bytes())
}

func decodeWindowState(raw []byte) *windowState {
	var st windowState
	if err := gob.NewDecoder(bytes.NewReader(raw)).Decode(&st); err != nil {
		panic("stream: decode window state: " + err.Error())
	}
	return &st
}

// decodeRecordKey reverses the length-prefixed composite key produced by
// windowKey and returns the record key segment.
func decodeRecordKey(key string) string {
	parts := decodeKey(key)
	if len(parts) < 4 {
		return ""
	}
	return parts[3]
}

// itoa avoids pulling in strconv for fixed numeric key segments.
func itoa(v int64) string {
	if v == 0 {
		return "0"
	}
	negative := v < 0
	if negative {
		v = -v
	}
	var buf [20]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	if negative {
		i--
		buf[i] = '-'
	}
	return string(buf[i:])
}
