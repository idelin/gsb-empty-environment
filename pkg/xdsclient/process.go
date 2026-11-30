package xdsclient

import "fmt"

// HandleResponse validates and applies one discovery response and returns the
// DiscoveryRequest (ACK or NACK) the transport must send back.
//
// Contract:
//   - SotW: any invalid resource rejects the whole batch atomically; nothing
//     is applied and the old active configuration keeps serving.
//   - Delta: only invalid changed resources are rejected; valid resources in
//     the same response are still applied, and removal still takes effect.
//   - Both modes: the returned request echoes the response_nonce, and a NACK
//     uses the last successfully ACKed version_info rather than the rejected
//     response version.
func (m *Manager) HandleResponse(resp *DiscoveryResponse) (*DiscoveryRequest, error) {
	if resp == nil {
		return nil, fmt.Errorf("xdsclient: nil response")
	}
	if !validType(resp.TypeURL) {
		return nil, fmt.Errorf("xdsclient: unknown resource type %q", resp.TypeURL)
	}
	mode := resp.Mode
	if mode == ModeUnspecified {
		mode = m.mode
	}
	if mode != m.mode {
		return nil, fmt.Errorf("xdsclient: response mode %v does not match manager mode %v", mode, m.mode)
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	// The nonce is recorded before validation: even a NACK must echo the
	// nonce of the response it rejects.
	m.lastNonce[resp.TypeURL] = resp.ResponseNonce

	if mode == ModeSotW {
		return m.handleSotW(resp), nil
	}
	return m.handleDelta(resp), nil
}

func (m *Manager) handleSotW(resp *DiscoveryResponse) *DiscoveryRequest {
	t := resp.TypeURL

	if err := validateBatch(t, resp.Resources, false); err != nil {
		m.stats.ValidationErrors++
		m.stats.NACKs++
		return m.nackRequest(resp, err)
	}

	// Split the incoming full set into heartbeats (identical held version)
	// and genuine upserts. Heartbeats only refresh TTL and never revalidate
	// or disturb the warming/active slots.
	store := m.stores[t]
	upserts := make([]*Resource, 0, len(resp.Resources))
	incoming := make(map[string]*Resource, len(resp.Resources))
	for _, r := range resp.Resources {
		// SotW resources generally carry no per-resource version: the
		// response-level version_info identifies the whole set, so
		// normalize before heartbeat classification. A changed response
		// always arrives under a new version_info.
		if r.Version == "" {
			r.Version = resp.VersionInfo
		}
		incoming[r.Name] = r
		if m.isHeartbeatLocked(t, r) {
			m.refreshTTLLocked(t, r.Name)
			m.stats.Heartbeats++
			continue
		}
		upserts = append(upserts, r)
	}

	// SotW omission means deletion. On a wildcard stream every absent name
	// is gone; on an explicit stream only subscribed names can be owned by
	// this stream, so only subscribed omissions delete.
	sub := m.subs[t]
	for name := range store.active {
		if _, keep := incoming[name]; keep {
			continue
		}
		if !sub.wildcard {
			if _, subscribed := sub.explicit[name]; !subscribed {
				continue
			}
		}
		m.dropResourceLocked(t, name)
	}
	for name := range store.warming {
		if _, keep := incoming[name]; keep {
			continue
		}
		if !sub.wildcard {
			if _, subscribed := sub.explicit[name]; !subscribed {
				continue
			}
		}
		m.dropResourceLocked(t, name)
	}

	for _, r := range upserts {
		m.upsertLocked(t, r.Clone())
	}

	m.recomputeAll()
	m.commitAckVersion(t, resp.VersionInfo)
	m.stats.ACKs++
	return m.ackRequest(resp)
}

func (m *Manager) handleDelta(resp *DiscoveryResponse) *DiscoveryRequest {
	t := resp.TypeURL

	// Validate only changed resources. A failure rejects the offending
	// resource: valid changes and removals still apply, while the rejected
	// resource keeps its previous active/warming state.
	valid := make([]*Resource, 0, len(resp.Resources))
	var firstErr error
	for _, r := range resp.Resources {
		if err := validateBatch(t, []*Resource{r}, false); err != nil {
			m.stats.ValidationErrors++
			if firstErr == nil {
				firstErr = err
			}
			continue
		}
		valid = append(valid, r)
	}

	for _, name := range resp.RemovedResources {
		// Delta deletion is explicit only: omission never deletes.
		m.dropResourceLocked(t, name)
	}

	for _, r := range valid {
		if m.isHeartbeatLocked(t, r) {
			m.refreshTTLLocked(t, r.Name)
			m.stats.Heartbeats++
			continue
		}
		m.upsertLocked(t, r.Clone())
	}

	m.recomputeAll()
	if firstErr != nil {
		m.stats.NACKs++
		return m.nackRequest(resp, firstErr)
	}
	// A NACK must keep the last successfully ACKed version_info, so the
	// system version only advances when the whole delta is valid.
	m.commitAckVersion(t, resp.VersionInfo)
	m.stats.ACKs++
	return m.ackRequest(resp)
}

// commitAckVersion records the system version of an accepted response. A Delta
// response may carry no version_info for resource-only updates, in which case
// the previously ACKed version is retained.
func (m *Manager) commitAckVersion(t ResourceType, version string) {
	if version != "" {
		m.lastAckedVersion[t] = version
	}
}

// isHeartbeatLocked reports whether r is a no-op heartbeat for an already held
// resource: same name and same per-resource version. Caller holds m.mu.
func (m *Manager) isHeartbeatLocked(t ResourceType, r *Resource) bool {
	held := m.heldResourceLocked(t, r.Name)
	return held != nil && held.Version == r.Version
}

// refreshTTLLocked re-arms the TTL timer for an existing slot without
// touching its content or running validation. Caller holds m.mu.
func (m *Manager) refreshTTLLocked(t ResourceType, name string) {
	store := m.stores[t]
	if e := store.active[name]; e != nil && e.resource.TTL > 0 {
		m.scheduleTTLLocked(t, name, e)
		return
	}
	if e := store.warming[name]; e != nil && e.resource.TTL > 0 {
		m.scheduleTTLLocked(t, name, e)
	}
}

func (m *Manager) ackRequest(resp *DiscoveryResponse) *DiscoveryRequest {
	sub := m.subs[resp.TypeURL]
	req := &DiscoveryRequest{
		TypeURL:       resp.TypeURL,
		Mode:          m.mode,
		Wildcard:      sub.wildcard,
		VersionInfo:   m.lastAckedVersion[resp.TypeURL],
		ResponseNonce: resp.ResponseNonce,
	}
	if !sub.wildcard {
		req.Names = sortedKeys(sub.explicit)
	}
	return req
}

// nackRequest always echoes the current response_nonce but pins version_info
// to the last successfully ACKed version, preventing the server's version
// bookkeeping from advancing on a rejected batch.
func (m *Manager) nackRequest(resp *DiscoveryResponse, cause error) *DiscoveryRequest {
	sub := m.subs[resp.TypeURL]
	req := &DiscoveryRequest{
		TypeURL:       resp.TypeURL,
		Mode:          m.mode,
		Wildcard:      sub.wildcard,
		VersionInfo:   m.lastAckedVersion[resp.TypeURL],
		ResponseNonce: resp.ResponseNonce,
		ErrorDetail: &ErrorDetail{
			Message: cause.Error(),
			Cause:   cause,
		},
	}
	if !sub.wildcard {
		req.Names = sortedKeys(sub.explicit)
	}
	return req
}
