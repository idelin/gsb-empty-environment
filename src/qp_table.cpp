#include "rdma_guard/qp_table.hpp"

#include <algorithm>
#include <utility>

namespace rdma_guard {

QpTable::QpTable(uint32_t psn_window_slots)
    : window_slots_(std::clamp(psn_window_slots, kMinPsnWindowSlots, kMaxPsnWindowSlots)) {}

bool QpTable::add(const QpDescriptor& descriptor) {
    if (descriptor.qp_number == 0 || descriptor.qp_number > kMaxQpNumber) {
        return false;
    }
    if (qps_.find(descriptor.qp_number) != qps_.end()) {
        return false;
    }

    QpContext context(window_slots_);
    context.qp_number = descriptor.qp_number;
    context.protection_domain = descriptor.protection_domain;
    context.state = descriptor.state;
    context.allowed_access = descriptor.allowed_access;
    qps_.emplace(descriptor.qp_number, std::move(context));
    return true;
}

bool QpTable::remove(uint32_t qp_number) {
    return qps_.erase(qp_number) != 0;
}

bool QpTable::setState(uint32_t qp_number, QpState state) {
    QpContext* qp = find(qp_number);
    if (qp == nullptr) {
        return false;
    }
    qp->state = state;
    return true;
}

bool QpTable::setAllowedAccess(uint32_t qp_number, uint32_t access_mask) {
    QpContext* qp = find(qp_number);
    if (qp == nullptr) {
        return false;
    }
    qp->allowed_access = access_mask;
    return true;
}

bool QpTable::setInitialPsn(uint32_t qp_number, uint32_t initial_psn) {
    QpContext* qp = find(qp_number);
    if (qp == nullptr) {
        return false;
    }
    qp->psn.reset(initial_psn & kPsnMask);
    return true;
}

QpContext* QpTable::find(uint32_t qp_number) {
    auto it = qps_.find(qp_number);
    return it == qps_.end() ? nullptr : &it->second;
}

const QpContext* QpTable::find(uint32_t qp_number) const {
    auto it = qps_.find(qp_number);
    return it == qps_.end() ? nullptr : &it->second;
}

}  // namespace rdma_guard
