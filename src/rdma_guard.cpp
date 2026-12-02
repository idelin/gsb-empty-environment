// rdma_guard implementation. Standard C++17 only.

#include "rdma_guard/rdma_guard.hpp"

#include <cstdint>
#include <limits>
#include <utility>

namespace rdma_guard {

namespace {

constexpr uint64_t kU64Max = std::numeric_limits<uint64_t>::max();

bool access_mask_is_known(Access access) {
    return (static_cast<uint32_t>(access) &
            ~static_cast<uint32_t>(Access::AllKnown)) == 0;
}

}  // namespace

const char* status_message(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::InvalidArgument:
            return "invalid argument";
        case Status::CapacityExceeded:
            return "state table capacity exceeded";
        case Status::PdNotFound:
            return "protection domain not found";
        case Status::QpNotFound:
            return "queue pair not found";
        case Status::QpNotActive:
            return "queue pair not active";
        case Status::MrNotFound:
            return "memory region not found";
        case Status::MwNotFound:
            return "memory window not found";
        case Status::KeyInvalid:
            return "memory key invalid (zero or index out of range)";
        case Status::KeyRevoked:
            return "memory key revoked (object deregistered/invalidated)";
        case Status::KeyTagMismatch:
            return "memory key tag mismatch (stale or replayed key)";
        case Status::MrNotRegistered:
            return "memory region is not registered";
        case Status::MwNotBound:
            return "memory window is not bound";
        case Status::MwAlreadyBound:
            return "memory window is already bound";
        case Status::MwInvalidated:
            return "memory window has been invalidated";
        case Status::ResourceInUse:
            return "resource is still referenced";
        case Status::PdMismatch:
            return "protection domain mismatch between key object and QP";
        case Status::QpMismatch:
            return "Type-2 memory window is bound to a different QP";
        case Status::PermissionDenied:
            return "operation not permitted by access flags";
        case Status::PermissionCombination:
            return "REMOTE_WRITE/REMOTE_ATOMIC requires LOCAL_WRITE at registration";
        case Status::MwBindNotAllowed:
            return "parent memory region does not grant MW_BIND";
        case Status::MwPermissionExceedsParent:
            return "memory window access flags exceed parent MR permissions";
        case Status::AddressOverflow:
            return "address + length wraps 64-bit address space";
        case Status::OutOfBounds:
            return "access range outside registered region/window";
        case Status::AlignmentError:
            return "atomic address is not 8-byte aligned";
    }
    return "unknown status";
}

AccessController::AccessController(GuardConfig config) : config_(config) {
    if (config_.max_key_slots == 0 || config_.max_key_slots > kKeyIndexMask + 1u) {
        // The key index field is 24 bits; clamp to the representable range.
        config_.max_key_slots = kKeyIndexMask + 1u;
    }
    if (config_.max_pds == 0) config_.max_pds = 1;
    if (config_.max_qps == 0) config_.max_qps = 1;
    if (config_.max_mrs == 0) config_.max_mrs = 1;
    if (config_.max_mws == 0) config_.max_mws = 1;

    key_slots_.resize(config_.max_key_slots);
    free_key_slots_.reserve(config_.max_key_slots);
    // Push in descending order so pop_back() hands out slot index 0 first,
    // making allocation order deterministic for tests and embedders.
    for (uint32_t index = config_.max_key_slots; index-- > 0;) {
        free_key_slots_.push_back(index);
    }
}

// ---------------------------------------------------------------------------
// Table lookups (caller holds mutex_)
// ---------------------------------------------------------------------------

const AccessController::PdEntry* AccessController::find_pd_locked(
        uint32_t number) const {
    if (number == 0 || number > pds_.size()) return nullptr;
    return &pds_[number - 1];
}

const AccessController::QpEntry* AccessController::find_qp_locked(
        uint32_t number) const {
    if (number == 0 || number > qps_.size()) return nullptr;
    return &qps_[number - 1];
}

const AccessController::MrEntry* AccessController::find_mr_locked(
        uint32_t id) const {
    if (id == 0 || id > mrs_.size()) return nullptr;
    return &mrs_[id - 1];
}

const AccessController::MwEntry* AccessController::find_mw_locked(
        uint32_t id) const {
    if (id == 0 || id > mws_.size()) return nullptr;
    return &mws_[id - 1];
}

// ---------------------------------------------------------------------------
// Key slot / tag management (caller holds mutex_)
// ---------------------------------------------------------------------------

Result<uint32_t> AccessController::allocate_key_locked(KeySlot::Owner owner,
                                                        uint32_t owner_id) {
    if (free_key_slots_.empty()) {
        return Status::CapacityExceeded;
    }
    const uint32_t slot_index = free_key_slots_.back();
    free_key_slots_.pop_back();

    KeySlot& slot = key_slots_[slot_index];
    // Advance the rolling tag on every issue, including reuse of a slot whose
    // previous key was revoked. uint8 wrap is the defined 8-bit tag space.
    slot.tag = static_cast<uint8_t>(slot.tag + 1u);
    slot.owner = owner;
    slot.owner_id = owner_id;

    return encode_memory_key(slot_index, slot.tag);
}

void AccessController::release_key_locked(uint32_t slot_index) {
    if (slot_index >= key_slots_.size()) return;
    KeySlot& slot = key_slots_[slot_index];
    slot.owner = KeySlot::OwnerNone;
    slot.owner_id = 0;
    // Intentionally keep slot.tag: the next allocation bumps it further, so
    // every previously issued key for this slot has a stale tag.
    free_key_slots_.push_back(slot_index);
}

Status AccessController::resolve_key_locked(uint32_t key,
                                             const KeySlot*& slot) const {
    if (key == 0) return Status::KeyInvalid;

    const uint32_t slot_index = key_slot_index(key);
    const uint8_t tag = key_tag_value(key);

    if (slot_index >= key_slots_.size()) return Status::KeyInvalid;

    const KeySlot& candidate = key_slots_[slot_index];
    if (candidate.owner == KeySlot::OwnerNone) {
        return Status::KeyRevoked;
    }
    if (candidate.tag != tag) {
        return Status::KeyTagMismatch;
    }
    slot = &candidate;
    return Status::Ok;
}

Status AccessController::resolve_object_locked(uint32_t key,
                                              ObjectView& view) const {
    const KeySlot* slot = nullptr;
    Status status = resolve_key_locked(key, slot);
    if (status != Status::Ok) return status;

    if (slot->owner == KeySlot::OwnerMr) {
        const MrEntry* mr = find_mr_locked(slot->owner_id);
        if (mr == nullptr) return Status::MrNotFound;
        if (mr->state != MrState::Registered) return Status::MrNotRegistered;
        view.pd_number = mr->pd_number;
        view.access = mr->access;
        view.base = mr->virtual_address;
        view.length = mr->length;
        view.mw = nullptr;
        return Status::Ok;
    }

    if (slot->owner == KeySlot::OwnerMw) {
        const MwEntry* mw = find_mw_locked(slot->owner_id);
        if (mw == nullptr) return Status::MwNotFound;
        if (mw->state == MwState::Unbound) return Status::MwNotBound;
        if (mw->state == MwState::Invalidated) return Status::MwInvalidated;
        view.pd_number = mw->pd_number;
        view.access = mw->access;
        view.base = mw->virtual_address;
        view.length = mw->length;
        view.mw = mw;
        return Status::Ok;
    }

    return Status::KeyInvalid;
}

// ---------------------------------------------------------------------------
// Address / length checks
// ---------------------------------------------------------------------------

Status AccessController::check_range_within(uint64_t region_base,
                                            uint64_t region_length,
                                            uint64_t address,
                                            uint64_t length,
                                            bool zero_length_allowed) {
    // Zero-length transfers touch no bytes. Per RDMA convention the address
    // is not range-checked (authorization still happens on the caller side).
    if (length == 0 && zero_length_allowed) return Status::Ok;

    // Overflow-safe [address, address + length) construction.
    if (length > kU64Max - address) return Status::AddressOverflow;
    const uint64_t access_end = address + length;

    // Region end is overflow-safe by construction of registration/bind.
    const uint64_t region_end = region_base + region_length;
    if (address < region_base || access_end > region_end) {
        return Status::OutOfBounds;
    }
    return Status::Ok;
}

Access AccessController::required_access_for(RemoteOperation operation) {
    switch (operation) {
        case RemoteOperation::Read:
            return Access::RemoteRead;
        case RemoteOperation::Write:
            return Access::RemoteWrite;
        case RemoteOperation::CompareAndSwap:
        case RemoteOperation::FetchAndAdd:
            return Access::RemoteAtomic;
    }
    return Access::None;
}

// ---------------------------------------------------------------------------
// Protection domains
// ---------------------------------------------------------------------------

Result<uint32_t> AccessController::create_protection_domain() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pds_.size() >= config_.max_pds) return Status::CapacityExceeded;

    PdEntry pd;
    pd.number = static_cast<uint32_t>(pds_.size()) + 1u;
    pd.active = true;
    pds_.push_back(pd);
    return pd.number;
}

bool AccessController::protection_domain_exists(uint32_t pd_number) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return find_pd_locked(pd_number) != nullptr;
}

Result<PdInfo> AccessController::protection_domain_info(
        uint32_t pd_number) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const PdEntry* pd = find_pd_locked(pd_number);
    if (pd == nullptr) return Status::PdNotFound;
    return PdInfo{pd->number};
}

// ---------------------------------------------------------------------------
// Queue pairs
// ---------------------------------------------------------------------------

Result<uint32_t> AccessController::create_queue_pair(uint32_t pd_number) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (find_pd_locked(pd_number) == nullptr) return Status::PdNotFound;
    if (qps_.size() >= config_.max_qps) return Status::CapacityExceeded;

    QpEntry qp;
    qp.number = static_cast<uint32_t>(qps_.size()) + 1u;
    qp.pd_number = pd_number;
    qp.state = QpState::Active;
    qps_.push_back(qp);
    return qp.number;
}

Status AccessController::destroy_queue_pair(uint32_t qp_number) {
    std::lock_guard<std::mutex> lock(mutex_);
    QpEntry* qp = const_cast<QpEntry*>(find_qp_locked(qp_number));
    if (qp == nullptr) return Status::QpNotFound;
    if (qp->state == QpState::Destroyed) return Status::QpNotActive;
    qp->state = QpState::Destroyed;
    return Status::Ok;
}

bool AccessController::queue_pair_exists(uint32_t qp_number) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return find_qp_locked(qp_number) != nullptr;
}

Result<QpInfo> AccessController::queue_pair_info(uint32_t qp_number) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const QpEntry* qp = find_qp_locked(qp_number);
    if (qp == nullptr) return Status::QpNotFound;
    return QpInfo{qp->number, qp->pd_number, qp->state};
}

// ---------------------------------------------------------------------------
// Memory regions
// ---------------------------------------------------------------------------

Result<MrInfo> AccessController::register_memory_region(
        const MrRegistration& registration) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (registration.pd_number == 0) return Status::InvalidArgument;
    if (find_pd_locked(registration.pd_number) == nullptr) {
        return Status::PdNotFound;
    }
    if (!access_mask_is_known(registration.access)) {
        return Status::InvalidArgument;
    }

    // Registration-time policy: granting REMOTE_WRITE or REMOTE_ATOMIC (either
    // one) without LOCAL_WRITE is an illegal combination that the HCA would
    // reject at registration.
    const uint32_t access_bits = static_cast<uint32_t>(registration.access);
    const uint32_t remote_mutation_bits =
        static_cast<uint32_t>(Access::RemoteWrite) |
        static_cast<uint32_t>(Access::RemoteAtomic);
    const bool grants_remote_mutation =
        (access_bits & remote_mutation_bits) != 0;
    if (grants_remote_mutation &&
        !has_permission(registration.access, Access::LocalWrite)) {
        return Status::PermissionCombination;
    }

    // The registered span itself must be representable without 64-bit wrap.
    if (registration.length != 0 &&
        registration.virtual_address > kU64Max - registration.length) {
        return Status::AddressOverflow;
    }

    if (mrs_.size() >= config_.max_mrs) return Status::CapacityExceeded;

    MrEntry mr;
    mr.id = static_cast<uint32_t>(mrs_.size()) + 1u;
    mr.pd_number = registration.pd_number;
    mr.virtual_address = registration.virtual_address;
    mr.length = registration.length;
    mr.access = registration.access;
    mr.state = MrState::Registered;

    Result<uint32_t> key = allocate_key_locked(KeySlot::OwnerMr, mr.id);
    if (!key.ok()) return key.status();
    mr.key = key.value();
    mr.key_slot = key_slot_index(mr.key);

    mrs_.push_back(mr);

    return MrInfo{mr.id, mr.pd_number, mr.key, mr.virtual_address, mr.length,
                  mr.access, mr.state};
}

Status AccessController::deregister_memory_region(uint32_t mr_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    MrEntry* mr = const_cast<MrEntry*>(find_mr_locked(mr_id));
    if (mr == nullptr) return Status::MrNotFound;
    if (mr->state != MrState::Registered) return Status::MrNotRegistered;

    // Refuse to tear down a region that still backs bound memory windows.
    for (const MwEntry& mw : mws_) {
        if (mw.parent_mr_id == mr_id && mw.state == MwState::Bound) {
            return Status::ResourceInUse;
        }
    }

    mr->state = MrState::Deregistered;
    release_key_locked(mr->key_slot);  // old key immediately dead
    return Status::Ok;
}

Result<MrInfo> AccessController::memory_region_info(uint32_t mr_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const MrEntry* mr = find_mr_locked(mr_id);
    if (mr == nullptr) return Status::MrNotFound;
    return MrInfo{mr->id, mr->pd_number, mr->key, mr->virtual_address,
                  mr->length, mr->access, mr->state};
}

// ---------------------------------------------------------------------------
// Memory windows
// ---------------------------------------------------------------------------

Result<MwInfo> AccessController::create_memory_window(
        const MwCreateRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (request.pd_number == 0) return Status::InvalidArgument;
    if (find_pd_locked(request.pd_number) == nullptr) return Status::PdNotFound;
    if (mws_.size() >= config_.max_mws) return Status::CapacityExceeded;

    MwEntry mw;
    mw.id = static_cast<uint32_t>(mws_.size()) + 1u;
    mw.pd_number = request.pd_number;
    mw.type = request.type;
    mw.state = MwState::Unbound;

    Result<uint32_t> key = allocate_key_locked(KeySlot::OwnerMw, mw.id);
    if (!key.ok()) return key.status();
    mw.key = key.value();
    mw.key_slot = key_slot_index(mw.key);

    mws_.push_back(mw);

    return MwInfo{mw.id, mw.pd_number, mw.key, mw.type, mw.state,
                  mw.parent_mr_id, mw.bound_qp_number, mw.virtual_address,
                  mw.length, mw.access};
}

Status AccessController::bind_memory_window(const MwBindRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);

    MwEntry* mw = const_cast<MwEntry*>(find_mw_locked(request.mw_id));
    if (mw == nullptr) return Status::MwNotFound;
    if (mw->state == MwState::Bound) return Status::MwAlreadyBound;
    if (mw->state == MwState::Invalidated) return Status::MwInvalidated;

    const MrEntry* parent = find_mr_locked(request.parent_mr_id);
    if (parent == nullptr) return Status::MrNotFound;
    if (parent->state != MrState::Registered) return Status::MrNotRegistered;

    // Binding a window onto an MR requires the MR to grant MW_BIND.
    if (!has_permission(parent->access, Access::MwBind)) {
        return Status::MwBindNotAllowed;
    }
    if (!access_mask_is_known(request.access)) {
        return Status::InvalidArgument;
    }
    // The window may only exercise permissions the parent MR itself has.
    if ((static_cast<uint32_t>(request.access) &
         ~static_cast<uint32_t>(parent->access)) != 0) {
        return Status::MwPermissionExceedsParent;
    }

    // A window must cover a non-empty, overflow-safe range.
    if (request.length == 0) return Status::InvalidArgument;
    if (request.virtual_address > kU64Max - request.length) {
        return Status::AddressOverflow;
    }
    const uint64_t window_end = request.virtual_address + request.length;
    const uint64_t parent_end = parent->virtual_address + parent->length;
    if (request.virtual_address < parent->virtual_address ||
        window_end > parent_end) {
        return Status::OutOfBounds;
    }

    uint32_t bound_qp = 0;
    if (mw->type == MwType::Type2) {
        const QpEntry* qp = find_qp_locked(request.qp_number);
        if (qp == nullptr) return Status::QpNotFound;
        if (qp->state != QpState::Active) return Status::QpNotActive;
        // A Type-2 window is pinned to a QP in its own protection domain.
        if (qp->pd_number != mw->pd_number) return Status::PdMismatch;
        bound_qp = qp->number;
    }

    mw->parent_mr_id = parent->id;
    mw->virtual_address = request.virtual_address;
    mw->length = request.length;
    mw->access = request.access;
    mw->bound_qp_number = bound_qp;
    mw->state = MwState::Bound;
    return Status::Ok;
}

Status AccessController::invalidate_memory_window(uint32_t mw_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    MwEntry* mw = const_cast<MwEntry*>(find_mw_locked(mw_id));
    if (mw == nullptr) return Status::MwNotFound;
    if (mw->state == MwState::Invalidated) return Status::MwInvalidated;

    mw->state = MwState::Invalidated;
    release_key_locked(mw->key_slot);  // old MW key immediately dead
    return Status::Ok;
}

Result<MwInfo> AccessController::memory_window_info(uint32_t mw_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const MwEntry* mw = find_mw_locked(mw_id);
    if (mw == nullptr) return Status::MwNotFound;
    return MwInfo{mw->id, mw->pd_number, mw->key, mw->type, mw->state,
                  mw->parent_mr_id, mw->bound_qp_number, mw->virtual_address,
                  mw->length, mw->access};
}

// ---------------------------------------------------------------------------
// Data-plane validation
// ---------------------------------------------------------------------------

Status AccessController::validate_local_sge(uint32_t qp_number,
                                            const Sge& sge,
                                            SgeUsage usage) const {
    std::lock_guard<std::mutex> lock(mutex_);

    const QpEntry* qp = find_qp_locked(qp_number);
    if (qp == nullptr) return Status::QpNotFound;
    if (qp->state != QpState::Active) return Status::QpNotActive;

    ObjectView object;
    Status status = resolve_object_locked(sge.l_key, object);
    if (status != Status::Ok) return status;

    // Strict PD identity: the SGE's MR/MW must belong to the QP's PD.
    if (object.pd_number != qp->pd_number) return Status::PdMismatch;

    if (usage == SgeUsage::LocalWrite &&
        !has_permission(object.access, Access::LocalWrite)) {
        return Status::PermissionDenied;
    }

    return check_range_within(object.base, object.length, sge.address,
                              sge.length, /*zero_length_allowed=*/true);
}

Status AccessController::validate_remote_operation(
        const RemoteRequest& request, RemoteOperation operation) const {
    std::lock_guard<std::mutex> lock(mutex_);

    const QpEntry* qp = find_qp_locked(request.qp_number);
    if (qp == nullptr) return Status::QpNotFound;
    if (qp->state != QpState::Active) return Status::QpNotActive;

    ObjectView object;
    Status status = resolve_object_locked(request.r_key, object);
    if (status != Status::Ok) return status;

    // Hardware-grade tenant isolation: key ownership alone is not enough;
    // the key object's PD must be exactly the requesting QP's PD.
    if (object.pd_number != qp->pd_number) return Status::PdMismatch;

    // Operation-specific permission bit.
    const Access required = required_access_for(operation);
    if (!has_permission(object.access, required)) {
        return Status::PermissionDenied;
    }

    // Type-2 MW lifecycle pinning: only the QP the window was bound to may
    // use it. Type-1 windows are PD-scoped and have no QP pin.
    if (object.mw != nullptr &&
        object.mw->type == MwType::Type2 &&
        object.mw->bound_qp_number != request.qp_number) {
        return Status::QpMismatch;
    }

    if (operation == RemoteOperation::CompareAndSwap ||
        operation == RemoteOperation::FetchAndAdd) {
        // Remote atomics always operate on an 8-byte naturally aligned word.
        if ((request.address & 0x7ull) != 0) {
            return Status::AlignmentError;
        }
        return check_range_within(object.base, object.length,
                                  request.address, /*length=*/8,
                                  /*zero_length_allowed=*/false);
    }

    return check_range_within(object.base, object.length,
                              request.address, request.length,
                              /*zero_length_allowed=*/true);
}

Statistics AccessController::statistics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statistics stats;
    stats.protection_domains = pds_.size();
    stats.queue_pairs = qps_.size();
    stats.memory_regions = mrs_.size();
    stats.memory_windows = mws_.size();
    stats.key_slots_total = key_slots_.size();
    for (const KeySlot& slot : key_slots_) {
        if (slot.owner != KeySlot::OwnerNone) ++stats.key_slots_in_use;
    }
    return stats;
}

}  // namespace rdma_guard
