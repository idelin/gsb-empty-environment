package admit

import "fmt"

// hostPool is the bounded host-memory quota pool that stages suspended
// (swap-out) jobs. It tracks a global capacity and optional per-tenant
// reservations. The manager holds its lock while using the pool.
type hostPool struct {
	capacity   uint64
	used       uint64
	tenantUsed map[string]uint64
}

func newHostPool(capacity uint64) *hostPool {
	return &hostPool{
		capacity:   capacity,
		tenantUsed: make(map[string]uint64),
	}
}

func (h *hostPool) available() uint64 {
	if h.used >= h.capacity {
		return 0
	}
	return h.capacity - h.used
}

// canReserve reports whether bytes fit the global pool and the tenant quota
// (quota == 0 means no per-tenant limit).
func (h *hostPool) canReserve(tenant string, bytes, tenantQuota uint64) error {
	if bytes > h.available() {
		return fmt.Errorf("%w: need %d host bytes, only %d of %d free",
			ErrSwapPoolFull, bytes, h.available(), h.capacity)
	}
	if tenantQuota > 0 && h.tenantUsed[tenant]+bytes > tenantQuota {
		return fmt.Errorf("%w: tenant %q would use %d of quota %d (already %d)",
			ErrTenantQuota, tenant, h.tenantUsed[tenant]+bytes, tenantQuota, h.tenantUsed[tenant])
	}
	return nil
}

// reserve commits a reservation after canReserve succeeded.
func (h *hostPool) reserve(tenant string, bytes uint64) {
	h.used += bytes
	h.tenantUsed[tenant] += bytes
}

// release returns bytes to the pool when a swapped job is restored.
func (h *hostPool) release(tenant string, bytes uint64) {
	if bytes >= h.used {
		h.used = 0
	} else {
		h.used -= bytes
	}
	if used := h.tenantUsed[tenant]; used <= bytes {
		delete(h.tenantUsed, tenant)
	} else {
		h.tenantUsed[tenant] = used - bytes
	}
}
