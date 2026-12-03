#pragma once

#include "rdma_guard/psn_window.hpp"
#include "rdma_guard/types.hpp"

#include <cstdint>
#include <unordered_map>

namespace rdma_guard {

struct QpContext {
    uint32_t qp_number = 0;
    uint32_t protection_domain = 0;
    QpState state = QpState::Reset;
    uint32_t allowed_access = kAccessRemoteAll | kAccessLocalWrite;
    PsnWindow psn;

    QpContext() : psn(kDefaultPsnWindowSlots) {}
    explicit QpContext(uint32_t psn_window_slots) : psn(psn_window_slots) {}
};

class QpTable {
public:
    explicit QpTable(uint32_t psn_window_slots = kDefaultPsnWindowSlots);

    // Adds a QP. Returns false if the QP number is invalid or already exists.
    bool add(const QpDescriptor& descriptor);

    bool remove(uint32_t qp_number);
    bool setState(uint32_t qp_number, QpState state);
    bool setAllowedAccess(uint32_t qp_number, uint32_t access_mask);
    bool setInitialPsn(uint32_t qp_number, uint32_t initial_psn);

    QpContext* find(uint32_t qp_number);
    const QpContext* find(uint32_t qp_number) const;

    size_t size() const noexcept { return qps_.size(); }
    uint32_t windowSlots() const noexcept { return window_slots_; }

private:
    uint32_t window_slots_;
    std::unordered_map<uint32_t, QpContext> qps_;
};

}  // namespace rdma_guard
