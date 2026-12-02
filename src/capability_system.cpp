#include "gsb/capability_system.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

namespace gsb {

namespace {

std::uint64_t bit_mask(std::uint8_t bits) noexcept {
    if (bits == 0) {
        return 0;
    }
    if (bits >= kCptrBitWidth) {
        return ~std::uint64_t{0};
    }
    return (std::uint64_t{1} << bits) - 1;
}

// Extracts the high-order `bits` of the still-unconsumed low `remaining`
// bits of the original CPtr.  Consumed high bits are represented by the
// decrease in `remaining_bits`.
std::uint64_t extract_current_high_bits(CPtr cptr,
                                      std::uint8_t bits,
                                      std::uint64_t remaining) noexcept {
    if (bits == 0) {
        return 0;
    }
    const std::uint64_t shift = remaining - static_cast<std::uint64_t>(bits);
    return (cptr >> shift) & bit_mask(bits);
}

} // namespace

const char* lookup_error_name(LookupError error) noexcept {
    switch (error) {
    case LookupError::Ok:
        return "Ok";
    case LookupError::InvalidRoot:
        return "InvalidRoot";
    case LookupError::InvalidCNodeConfiguration:
        return "InvalidCNodeConfiguration";
    case LookupError::GuardMismatch:
        return "GuardMismatch";
    case LookupError::InsufficientRemainingBits:
        return "InsufficientRemainingBits";
    case LookupError::DepthLimitExceeded:
        return "DepthLimitExceeded";
    case LookupError::CNodeCycle:
        return "CNodeCycle";
    case LookupError::SlotEmpty:
        return "SlotEmpty";
    case LookupError::NotCNode:
        return "NotCNode";
    }
    return "UnknownLookupError";
}

const char* error_code_name(ErrorCode error) noexcept {
    switch (error) {
    case ErrorCode::Ok:
        return "Ok";
    case ErrorCode::InvalidArgument:
        return "InvalidArgument";
    case ErrorCode::InvalidCNodeConfiguration:
        return "InvalidCNodeConfiguration";
    case ErrorCode::InvalidObjectLayout:
        return "InvalidObjectLayout";
    case ErrorCode::InvalidCount:
        return "InvalidCount";
    case ErrorCode::UnknownCNode:
        return "UnknownCNode";
    case ErrorCode::UnknownCapability:
        return "UnknownCapability";
    case ErrorCode::UnknownUntyped:
        return "UnknownUntyped";
    case ErrorCode::LookupFailed:
        return "LookupFailed";
    case ErrorCode::NotUntyped:
        return "NotUntyped";
    case ErrorCode::SlotOutOfRange:
        return "SlotOutOfRange";
    case ErrorCode::SlotOccupied:
        return "SlotOccupied";
    case ErrorCode::SlotRangeTooLarge:
        return "SlotRangeTooLarge";
    case ErrorCode::Overflow:
        return "Overflow";
    case ErrorCode::OutOfSpace:
        return "OutOfSpace";
    case ErrorCode::RightsEscalation:
        return "RightsEscalation";
    case ErrorCode::BadgeModification:
        return "BadgeModification";
    case ErrorCode::WatermarkBusy:
        return "WatermarkBusy";
    case ErrorCode::AlreadyRevoked:
        return "AlreadyRevoked";
    case ErrorCode::IntegrityViolation:
        return "IntegrityViolation";
    }
    return "UnknownErrorCode";
}

CPtrPackingResult encode_cptr(const std::vector<CPtrStep>& path) {
    CPtrPackingResult result;
    CPtr cptr = 0;
    std::uint64_t used_bits = 0;

    for (const CPtrStep& step : path) {
        if (step.guard_bits > kCptrBitWidth || step.radix_bits > kCptrBitWidth) {
            result.error = ErrorCode::InvalidCNodeConfiguration;
            return result;
        }
        const std::uint64_t descriptor_bits =
            static_cast<std::uint64_t>(step.guard_bits) + step.radix_bits;
        if (used_bits + descriptor_bits > kCptrBitWidth) {
            result.error = ErrorCode::Overflow;
            return result;
        }

        const std::uint64_t guard_mask = bit_mask(step.guard_bits);
        if ((step.guard_value & ~guard_mask) != 0) {
            result.error = ErrorCode::InvalidArgument;
            return result;
        }
        const std::uint64_t index_mask = bit_mask(step.radix_bits);
        if ((step.slot & ~index_mask) != 0) {
            result.error = ErrorCode::SlotOutOfRange;
            return result;
        }

        if (step.guard_bits != 0) {
            const std::uint64_t guard_shift =
                kCptrBitWidth - used_bits - step.guard_bits;
            cptr |= (step.guard_value & guard_mask) << guard_shift;
        }
        if (step.radix_bits != 0) {
            const std::uint64_t index_shift =
                kCptrBitWidth - used_bits - step.guard_bits - step.radix_bits;
            cptr |= (step.slot & index_mask) << index_shift;
        }

        used_bits += descriptor_bits;
    }

    result.cptr = cptr;
    return result;
}

CPtrPackingResult encode_cptr(std::initializer_list<CPtrStep> path) {
    return encode_cptr(std::vector<CPtrStep>(path));
}

ObjectLayout default_object_layout(CapabilityType type,
                                   std::uint8_t cnode_radix_bits) noexcept {
    switch (type) {
    case CapabilityType::Frame:
    case CapabilityType::PageTable:
        return ObjectLayout{4096, 4096};
    case CapabilityType::Endpoint:
    case CapabilityType::Notification:
        return ObjectLayout{64, 16};
    case CapabilityType::TCB:
        return ObjectLayout{512, 64};
    case CapabilityType::CNode: {
        CNodeConfig config;
        config.radix_bits = cnode_radix_bits;
        if (!config.valid()) {
            return ObjectLayout{0, 0};
        }
        const std::uint64_t slot_count = config.slot_count();
        return ObjectLayout{slot_count * 16U, 16};
    }
    case CapabilityType::Untyped:
    case CapabilityType::None:
    case CapabilityType::OtherKernelObject:
        return ObjectLayout{64, 16};
    }
    return ObjectLayout{64, 16};
}

CapabilitySystem::CapabilitySystem() : lookup_options_{} {}

CapabilitySystem::CapabilitySystem(LookupOptions lookup_options)
    : lookup_options_(lookup_options) {}

CapabilitySystem::CNode* CapabilitySystem::find_cnode(CNodeId id) {
    if (id == kInvalidId || id > c_nodes_.size()) {
        return nullptr;
    }
    return &c_nodes_[static_cast<std::size_t>(id - 1)];
}

const CapabilitySystem::CNode* CapabilitySystem::find_cnode(CNodeId id) const {
    if (id == kInvalidId || id > c_nodes_.size()) {
        return nullptr;
    }
    return &c_nodes_[static_cast<std::size_t>(id - 1)];
}

CapabilitySystem::Capability* CapabilitySystem::find_capability(CapId id) {
    if (id == kInvalidId || id > capabilities_.size()) {
        return nullptr;
    }
    return &capabilities_[static_cast<std::size_t>(id - 1)];
}

const CapabilitySystem::Capability* CapabilitySystem::find_capability(CapId id) const {
    if (id == kInvalidId || id > capabilities_.size()) {
        return nullptr;
    }
    return &capabilities_[static_cast<std::size_t>(id - 1)];
}

CapabilitySystem::UntypedObject* CapabilitySystem::find_untyped(UntypedId id) {
    if (id == kInvalidId || id > untypeds_.size()) {
        return nullptr;
    }
    return &untypeds_[static_cast<std::size_t>(id - 1)];
}

const CapabilitySystem::UntypedObject* CapabilitySystem::find_untyped(UntypedId id) const {
    if (id == kInvalidId || id > untypeds_.size()) {
        return nullptr;
    }
    return &untypeds_[static_cast<std::size_t>(id - 1)];
}

CapabilitySystem::KernelObject* CapabilitySystem::find_object(ObjectId id) {
    if (id == kInvalidId || id > objects_.size()) {
        return nullptr;
    }
    return &objects_[static_cast<std::size_t>(id - 1)];
}

const CapabilitySystem::KernelObject* CapabilitySystem::find_object(ObjectId id) const {
    if (id == kInvalidId || id > objects_.size()) {
        return nullptr;
    }
    return &objects_[static_cast<std::size_t>(id - 1)];
}

CNodeId CapabilitySystem::create_cnode(const CNodeConfig& config,
                                      ErrorCode* error) {
    if (!config.valid()) {
        if (error != nullptr) {
            *error = ErrorCode::InvalidCNodeConfiguration;
        }
        return kInvalidId;
    }

    CNode node;
    node.id = static_cast<CNodeId>(c_nodes_.size() + 1);
    node.config = config;
    node.slots.assign(static_cast<std::size_t>(config.slot_count()), kInvalidId);
    c_nodes_.push_back(std::move(node));

    if (root_ == kInvalidId) {
        root_ = static_cast<CNodeId>(c_nodes_.size());
    }
    if (error != nullptr) {
        *error = ErrorCode::Ok;
    }
    return static_cast<CNodeId>(c_nodes_.size());
}

ErrorCode CapabilitySystem::set_root(CNodeId id) {
    if (find_cnode(id) == nullptr) {
        return ErrorCode::UnknownCNode;
    }
    root_ = id;
    return ErrorCode::Ok;
}

CNodeId CapabilitySystem::root() const noexcept {
    return root_;
}

const CNodeConfig* CapabilitySystem::cnode_config(CNodeId id) const noexcept {
    const CNode* node = find_cnode(id);
    return node == nullptr ? nullptr : &node->config;
}

CapId CapabilitySystem::install_cnode(CNodeId owner,
                                     SlotIndex slot,
                                     CNodeId child,
                                     Rights rights,
                                     std::uint64_t badge,
                                     ErrorCode* error) {
    CNode* owner_node = find_cnode(owner);
    const CNode* child_node = find_cnode(child);
    if (owner_node == nullptr || child_node == nullptr) {
        if (error != nullptr) {
            *error = ErrorCode::UnknownCNode;
        }
        return kInvalidId;
    }
    if (slot >= owner_node->slots.size()) {
        if (error != nullptr) {
            *error = ErrorCode::SlotOutOfRange;
        }
        return kInvalidId;
    }
    if (owner_node->slots[static_cast<std::size_t>(slot)] != kInvalidId) {
        if (error != nullptr) {
            *error = ErrorCode::SlotOccupied;
        }
        return kInvalidId;
    }

    Capability capability;
    capability.type = CapabilityType::CNode;
    capability.rights = rights;
    capability.badge = badge;
    capability.cnode_id = owner;
    capability.slot = slot;
    capability.object_id = static_cast<ObjectId>(child);
    capability.alive = true;

    const CapId cap_id = add_capability(capability);
    owner_node->slots[static_cast<std::size_t>(slot)] = cap_id;
    if (error != nullptr) {
        *error = ErrorCode::Ok;
    }
    return cap_id;
}

CapId CapabilitySystem::install_untyped(CNodeId owner,
                                       SlotIndex slot,
                                       std::uint64_t physical_base,
                                       std::uint8_t size_bits,
                                       ErrorCode* error) {
    CNode* owner_node = find_cnode(owner);
    if (owner_node == nullptr) {
        if (error != nullptr) {
            *error = ErrorCode::UnknownCNode;
        }
        return kInvalidId;
    }
    if (slot >= owner_node->slots.size()) {
        if (error != nullptr) {
            *error = ErrorCode::SlotOutOfRange;
        }
        return kInvalidId;
    }
    if (owner_node->slots[static_cast<std::size_t>(slot)] != kInvalidId) {
        if (error != nullptr) {
            *error = ErrorCode::SlotOccupied;
        }
        return kInvalidId;
    }
    if (size_bits >= 64) {
        if (error != nullptr) {
            *error = ErrorCode::Overflow;
        }
        return kInvalidId;
    }

    const std::uint64_t size_bytes = std::uint64_t{1} << size_bits;
    if (physical_base > std::numeric_limits<std::uint64_t>::max() - size_bytes) {
        if (error != nullptr) {
            *error = ErrorCode::Overflow;
        }
        return kInvalidId;
    }

    UntypedObject untyped;
    untyped.id = static_cast<UntypedId>(untypeds_.size() + 1);
    untyped.physical_base = physical_base;
    untyped.size_bits = size_bits;
    untyped.size_bytes = size_bytes;
    untypeds_.push_back(std::move(untyped));
    const UntypedId untyped_id = static_cast<UntypedId>(untypeds_.size());

    Capability capability;
    capability.type = CapabilityType::Untyped;
    capability.rights = Rights::All;
    capability.cnode_id = owner;
    capability.slot = slot;
    capability.untyped_id = untyped_id;
    capability.alive = true;

    const CapId cap_id = add_capability(capability);
    owner_node->slots[static_cast<std::size_t>(slot)] = cap_id;
    if (error != nullptr) {
        *error = ErrorCode::Ok;
    }
    return cap_id;
}

LookupResult CapabilitySystem::lookup(CPtr cptr) const {
    return resolve(root_, cptr, lookup_options_);
}

LookupResult CapabilitySystem::lookup(CNodeId root,
                                     CPtr cptr,
                                     LookupOptions options) const {
    return resolve(root, cptr, options);
}

LookupResult CapabilitySystem::resolve(CNodeId root,
                                       CPtr cptr,
                                       LookupOptions options) const {
    LookupResult result;

    const CNode* root_node = find_cnode(root);
    if (root_node == nullptr) {
        result.error = LookupError::InvalidRoot;
        return result;
    }
    if (options.max_steps == 0) {
        result.error = LookupError::DepthLimitExceeded;
        result.level = 0;
        return result;
    }

    std::vector<CNodeId> visited;
    visited.reserve(options.max_steps);
    CNodeId current = root;
    visited.push_back(root);
    std::uint64_t remaining = kCptrBitWidth;
    std::uint32_t completed_levels = 0;

    while (true) {
        if (completed_levels >= options.max_steps) {
            result.error = LookupError::DepthLimitExceeded;
            result.cnode_id = current;
            result.level = completed_levels;
            result.remaining_bits = remaining;
            return result;
        }

        const CNode* cnode = find_cnode(current);
        if (cnode == nullptr) {
            result.error = LookupError::InvalidRoot;
            result.cnode_id = current;
            result.level = completed_levels + 1;
            result.remaining_bits = remaining;
            return result;
        }

        const CNodeConfig& config = cnode->config;
        if (!config.valid()) {
            result.error = LookupError::InvalidCNodeConfiguration;
            result.cnode_id = current;
            result.level = completed_levels + 1;
            result.remaining_bits = remaining;
            return result;
        }

        const std::uint32_t level = completed_levels + 1;
        const std::uint32_t descriptor_bits =
            static_cast<std::uint32_t>(config.guard_bits) + config.radix_bits;
        if (descriptor_bits > remaining) {
            result.error = LookupError::InsufficientRemainingBits;
            result.cnode_id = current;
            result.level = level;
            result.remaining_bits = remaining;
            return result;
        }

        const std::uint64_t extracted_guard =
            extract_current_high_bits(cptr, config.guard_bits, remaining);
        const std::uint64_t expected_guard =
            config.guard_value & bit_mask(config.guard_bits);
        if (extracted_guard != expected_guard) {
            result.error = LookupError::GuardMismatch;
            result.cnode_id = current;
            result.level = level;
            result.remaining_bits = remaining;
            return result;
        }

        const std::uint64_t index_shift = remaining - descriptor_bits;
        const SlotIndex slot_index =
            (cptr >> index_shift) & bit_mask(config.radix_bits);

        completed_levels += 1;
        const std::uint64_t next_remaining = remaining - descriptor_bits;

        if (slot_index >= cnode->slots.size()) {
            result.error = LookupError::InvalidCNodeConfiguration;
            result.cnode_id = current;
            result.slot = slot_index;
            result.level = level;
            result.remaining_bits = next_remaining;
            return result;
        }

        const CapId cap_id =
            cnode->slots[static_cast<std::size_t>(slot_index)];
        if (cap_id == kInvalidId) {
            result.error = LookupError::SlotEmpty;
            result.cnode_id = current;
            result.slot = slot_index;
            result.level = level;
            result.remaining_bits = next_remaining;
            return result;
        }

        const Capability* capability = find_capability(cap_id);
        if (capability == nullptr || !capability->alive) {
            result.error = LookupError::SlotEmpty;
            result.cap_id = cap_id;
            result.cnode_id = current;
            result.slot = slot_index;
            result.level = level;
            result.remaining_bits = next_remaining;
            return result;
        }

        if (next_remaining == 0 ||
            capability->type != CapabilityType::CNode) {
            result.error = LookupError::Ok;
            result.cap_id = cap_id;
            result.cnode_id = current;
            result.slot = slot_index;
            result.level = level;
            result.remaining_bits = next_remaining;
            return result;
        }

        const CNodeId next_cnode = static_cast<CNodeId>(capability->object_id);
        if (find_cnode(next_cnode) == nullptr) {
            result.error = LookupError::InvalidRoot;
            result.cap_id = cap_id;
            result.cnode_id = current;
            result.slot = slot_index;
            result.level = level;
            result.remaining_bits = next_remaining;
            return result;
        }
        if (std::find(visited.begin(), visited.end(), next_cnode) != visited.end()) {
            result.error = LookupError::CNodeCycle;
            result.cap_id = cap_id;
            result.cnode_id = current;
            result.slot = slot_index;
            result.level = level;
            result.remaining_bits = next_remaining;
            return result;
        }

        visited.push_back(next_cnode);
        current = next_cnode;
        remaining = next_remaining;
    }
}

CapId CapabilitySystem::add_capability(const Capability& initial) {
    Capability record = initial;
    record.id = static_cast<CapId>(capabilities_.size() + 1);
    capabilities_.push_back(std::move(record));
    return record.id;
}

void CapabilitySystem::clear_slot_reference(const Capability& capability) {
    CNode* cnode = find_cnode(capability.cnode_id);
    if (cnode == nullptr || capability.slot >= cnode->slots.size()) {
        return;
    }
    const auto index = static_cast<std::size_t>(capability.slot);
    if (cnode->slots[index] == capability.id) {
        cnode->slots[index] = kInvalidId;
    }
}

RetypeOutcome CapabilitySystem::retype(const RetypeRequest& request) {
    RetypeOutcome outcome;

    const LookupResult source_lookup = lookup(request.untyped_cptr);
    if (!source_lookup.ok()) {
        outcome.error = ErrorCode::LookupFailed;
        outcome.lookup_error = source_lookup.error;
        outcome.message = lookup_error_name(source_lookup.error);
        return outcome;
    }

    const CapId untyped_cap_id = source_lookup.cap_id;
    const Capability* untyped_cap = find_capability(untyped_cap_id);
    if (untyped_cap == nullptr || untyped_cap->type != CapabilityType::Untyped) {
        outcome.error = ErrorCode::NotUntyped;
        outcome.message = "CPtr does not name an Untyped capability";
        return outcome;
    }
    const UntypedId untyped_id = untyped_cap->untyped_id;
    UntypedObject* untyped = find_untyped(untyped_id);
    if (untyped == nullptr) {
        outcome.error = ErrorCode::UnknownUntyped;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }

    ObjectLayout layout = request.layout;
    if (layout.size_bytes == 0) {
        layout = default_object_layout(request.target_type,
                                        request.cnode_radix_bits);
    }
    if (!layout.valid()) {
        outcome.error = ErrorCode::InvalidObjectLayout;
        outcome.message = "Object size must be nonzero and alignment must be a power of two dividing size";
        return outcome;
    }
    if (request.count == 0) {
        outcome.error = ErrorCode::InvalidCount;
        outcome.message = "Retype count must be nonzero";
        return outcome;
    }

    CNode* destination = find_cnode(request.destination_cnode);
    if (destination == nullptr) {
        outcome.error = ErrorCode::UnknownCNode;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }
    if (request.first_slot >= destination->slots.size()) {
        outcome.error = ErrorCode::SlotOutOfRange;
        outcome.message = "First destination slot is outside the CNode";
        return outcome;
    }
    const std::uint64_t alignment_mask = layout.alignment - 1;
    if (untyped->free_index >
        std::numeric_limits<std::uint64_t>::max() - alignment_mask) {
        outcome.error = ErrorCode::Overflow;
        outcome.message = "Alignment advancement overflows offset";
        return outcome;
    }
    const std::uint64_t aligned_offset =
        (untyped->free_index + alignment_mask) & ~alignment_mask;
    if (aligned_offset > untyped->size_bytes) {
        outcome.error = ErrorCode::OutOfSpace;
        outcome.message = "Aligned watermark is outside Untyped";
        return outcome;
    }
    if (layout.size_bytes >
        std::numeric_limits<std::uint64_t>::max() / request.count) {
        outcome.error = ErrorCode::Overflow;
        outcome.message = "count * object_size overflows uint64";
        return outcome;
    }
    const std::uint64_t total_bytes = request.count * layout.size_bytes;
    if (total_bytes > untyped->size_bytes - aligned_offset) {
        outcome.error = ErrorCode::OutOfSpace;
        outcome.message = "Retype range exceeds remaining Untyped space";
        return outcome;
    }
    const std::uint64_t end_offset = aligned_offset + total_bytes;
    if (untyped->physical_base >
        std::numeric_limits<std::uint64_t>::max() - end_offset) {
        outcome.error = ErrorCode::Overflow;
        outcome.message = "Physical address range overflows uint64";
        return outcome;
    }

    const std::uint64_t destination_slots_available =
        destination->slots.size() - request.first_slot;
    if (request.count > destination_slots_available) {
        outcome.error = ErrorCode::SlotRangeTooLarge;
        outcome.message = "Requested slot range extends beyond the destination CNode";
        return outcome;
    }
    for (std::uint64_t i = 0; i < request.count; ++i) {
        const SlotIndex slot = request.first_slot + i;
        if (destination->slots[static_cast<std::size_t>(slot)] != kInvalidId) {
            outcome.error = ErrorCode::SlotOccupied;
            outcome.message = "Destination slot " + std::to_string(slot) +
                              " is not empty";
            return outcome;
        }
    }

    outcome.untyped_id = untyped->id;
    outcome.aligned_offset = aligned_offset;
    outcome.end_offset = end_offset;

    for (std::uint64_t i = 0; i < request.count; ++i) {
        const std::uint64_t object_offset =
            aligned_offset + i * layout.size_bytes;
        const std::uint64_t physical_address =
            untyped->physical_base + object_offset;

        KernelObject object;
        object.id = static_cast<ObjectId>(objects_.size() + 1);
        object.type = request.target_type;
        object.untyped_id = untyped->id;
        object.offset = object_offset;
        object.size = layout.size_bytes;
        object.alignment = layout.alignment;
        object.physical_address = physical_address;
        objects_.push_back(object);
        KernelObject& stored_object = objects_.back();
        const ObjectId object_id = stored_object.id;

        Capability capability;
        capability.type = request.target_type;
        capability.rights = Rights::All;
        capability.cnode_id = destination->id;
        capability.slot = request.first_slot + i;
        capability.parent = untyped_cap_id;
        capability.object_id = object_id;
        capability.untyped_id = untyped->id;
        capability.alive = true;

        const CapId cap_id = add_capability(capability);
        stored_object.root_capability = cap_id;
        destination->slots[static_cast<std::size_t>(capability.slot)] = cap_id;
        capabilities_[static_cast<std::size_t>(untyped_cap_id - 1)]
            .children.push_back(cap_id);

        Allocation allocation;
        allocation.object_id = object_id;
        allocation.offset = object_offset;
        allocation.size = layout.size_bytes;
        allocation.root_capability = cap_id;
        allocation.revoked = false;
        untyped->allocations.push_back(allocation);

        outcome.object_ids.push_back(object_id);
        outcome.cap_ids.push_back(cap_id);
    }

    untyped->free_index = end_offset;
    outcome.error = ErrorCode::Ok;
    return outcome;
}

DeriveOutcome CapabilitySystem::copy(const CopyRequest& request) {
    DeriveOutcome outcome;
    const LookupResult source_lookup = lookup(request.source_cptr);
    if (!source_lookup.ok()) {
        outcome.error = ErrorCode::LookupFailed;
        outcome.lookup_error = source_lookup.error;
        outcome.message = lookup_error_name(source_lookup.error);
        return outcome;
    }

    const CapId source_id = source_lookup.cap_id;
    const Capability* source = find_capability(source_id);
    CNode* destination = find_cnode(request.destination_cnode);
    if (source == nullptr || !source->alive) {
        outcome.error = ErrorCode::UnknownCapability;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }
    if (destination == nullptr) {
        outcome.error = ErrorCode::UnknownCNode;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }
    if (request.destination_slot >= destination->slots.size()) {
        outcome.error = ErrorCode::SlotOutOfRange;
        outcome.message = "Destination slot is outside the CNode";
        return outcome;
    }
    if (destination->slots[static_cast<std::size_t>(request.destination_slot)] !=
        kInvalidId) {
        outcome.error = ErrorCode::SlotOccupied;
        outcome.message = "Destination slot is occupied";
        return outcome;
    }
    if (!rights_are_subset(request.rights, source->rights)) {
        outcome.error = ErrorCode::RightsEscalation;
        outcome.message = "Derived rights contain a bit absent from source rights";
        return outcome;
    }

    Capability derived = *source;
    derived.rights = request.rights;
    derived.badge = source->badge;
    derived.cnode_id = destination->id;
    derived.slot = request.destination_slot;
    derived.parent = source_id;
    derived.children.clear();
    derived.alive = true;

    const CapId derived_id = add_capability(derived);
    destination->slots[static_cast<std::size_t>(request.destination_slot)] =
        derived_id;
    capabilities_[static_cast<std::size_t>(source_id - 1)]
        .children.push_back(derived_id);

    outcome.cap_id = derived_id;
    outcome.error = ErrorCode::Ok;
    return outcome;
}

DeriveOutcome CapabilitySystem::mint(const MintRequest& request) {
    DeriveOutcome outcome;
    const LookupResult source_lookup = lookup(request.source_cptr);
    if (!source_lookup.ok()) {
        outcome.error = ErrorCode::LookupFailed;
        outcome.lookup_error = source_lookup.error;
        outcome.message = lookup_error_name(source_lookup.error);
        return outcome;
    }

    const CapId source_id = source_lookup.cap_id;
    const Capability* source = find_capability(source_id);
    CNode* destination = find_cnode(request.destination_cnode);
    if (source == nullptr || !source->alive) {
        outcome.error = ErrorCode::UnknownCapability;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }
    if (destination == nullptr) {
        outcome.error = ErrorCode::UnknownCNode;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }
    if (request.destination_slot >= destination->slots.size()) {
        outcome.error = ErrorCode::SlotOutOfRange;
        outcome.message = "Destination slot is outside the CNode";
        return outcome;
    }
    if (destination->slots[static_cast<std::size_t>(request.destination_slot)] !=
        kInvalidId) {
        outcome.error = ErrorCode::SlotOccupied;
        outcome.message = "Destination slot is occupied";
        return outcome;
    }
    if (!rights_are_subset(request.rights, source->rights)) {
        outcome.error = ErrorCode::RightsEscalation;
        outcome.message = "Minted rights contain a bit absent from source rights";
        return outcome;
    }
    if (source->badge != 0 && request.badge != source->badge) {
        outcome.error = ErrorCode::BadgeModification;
        outcome.message = "A non-zero source Badge cannot be changed";
        return outcome;
    }

    Capability derived = *source;
    derived.rights = request.rights;
    derived.badge = request.badge;
    derived.cnode_id = destination->id;
    derived.slot = request.destination_slot;
    derived.parent = source_id;
    derived.children.clear();
    derived.alive = true;

    const CapId derived_id = add_capability(derived);
    destination->slots[static_cast<std::size_t>(request.destination_slot)] =
        derived_id;
    capabilities_[static_cast<std::size_t>(source_id - 1)]
        .children.push_back(derived_id);

    outcome.cap_id = derived_id;
    outcome.error = ErrorCode::Ok;
    return outcome;
}

void CapabilitySystem::mark_allocation_revoked(Capability& root_capability) {
    if (root_capability.object_id == kInvalidId ||
        root_capability.untyped_id == kInvalidId) {
        return;
    }
    KernelObject* object = find_object(root_capability.object_id);
    if (object == nullptr || object->root_capability != root_capability.id) {
        return;
    }
    object->revoked = true;
    UntypedObject* untyped = find_untyped(root_capability.untyped_id);
    if (untyped == nullptr) {
        return;
    }
    for (Allocation& allocation : untyped->allocations) {
        if (allocation.object_id == object->id) {
            allocation.revoked = true;
        }
    }
}

void CapabilitySystem::collect_reclaimable_untyped(
    const std::vector<CapId>& revoked,
    std::vector<UntypedId>& reclaimable) const {
    std::vector<UntypedId> candidate_ids;
    for (CapId cap_id : revoked) {
        const Capability* capability = find_capability(cap_id);
        if (capability == nullptr || capability->untyped_id == kInvalidId) {
            continue;
        }
        if (std::find(candidate_ids.begin(), candidate_ids.end(),
                      capability->untyped_id) == candidate_ids.end()) {
            candidate_ids.push_back(capability->untyped_id);
        }
    }

    for (UntypedId untyped_id : candidate_ids) {
        if (untyped_watermark_reclaimable(untyped_id) &&
            std::find(reclaimable.begin(), reclaimable.end(), untyped_id) ==
                reclaimable.end()) {
            reclaimable.push_back(untyped_id);
        }
    }
}

RevokeOutcome CapabilitySystem::revoke(CPtr target) {
    RevokeOutcome outcome;
    const LookupResult lookup_result = lookup(target);
    if (!lookup_result.ok()) {
        outcome.error = ErrorCode::LookupFailed;
        outcome.lookup_error = lookup_result.error;
        outcome.message = lookup_error_name(lookup_result.error);
        return outcome;
    }
    return revoke_capability(lookup_result.cap_id);
}

RevokeOutcome CapabilitySystem::revoke_capability(CapId target) {
    RevokeOutcome outcome;
    const Capability* root = find_capability(target);
    if (root == nullptr) {
        outcome.error = ErrorCode::UnknownCapability;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }
    if (!root->alive) {
        outcome.error = ErrorCode::AlreadyRevoked;
        outcome.message = error_code_name(outcome.error);
        return outcome;
    }

    std::vector<CapId> doomed;
    std::vector<CapId> seen;
    std::vector<CapId> stack{target};

    while (!stack.empty()) {
        const CapId current = stack.back();
        stack.pop_back();
        if (std::find(seen.begin(), seen.end(), current) != seen.end()) {
            continue;
        }
        seen.push_back(current);

        Capability* capability = find_capability(current);
        if (capability == nullptr || !capability->alive) {
            continue;
        }
        doomed.push_back(current);
        for (CapId child : capability->children) {
            stack.push_back(child);
        }
    }

    for (CapId cap_id : doomed) {
        Capability* capability = find_capability(cap_id);
        if (capability == nullptr) {
            continue;
        }
        capability->alive = false;
        clear_slot_reference(*capability);
        mark_allocation_revoked(*capability);
        outcome.revoked_capabilities.push_back(cap_id);
    }

    collect_reclaimable_untyped(outcome.revoked_capabilities,
                               outcome.watermarks_now_reclaimable);
    outcome.error = ErrorCode::Ok;
    return outcome;
}

bool CapabilitySystem::untyped_watermark_reclaimable(UntypedId id) const {
    const UntypedObject* untyped = find_untyped(id);
    if (untyped == nullptr) {
        return false;
    }
    for (const Allocation& allocation : untyped->allocations) {
        if (!allocation.revoked) {
            return false;
        }
    }
    return true;
}

ErrorCode CapabilitySystem::reset_untyped_watermark(UntypedId id) {
    UntypedObject* untyped = find_untyped(id);
    if (untyped == nullptr) {
        return ErrorCode::UnknownUntyped;
    }
    if (!untyped_watermark_reclaimable(id)) {
        return ErrorCode::WatermarkBusy;
    }
    untyped->free_index = 0;
    return ErrorCode::Ok;
}

ErrorCode CapabilitySystem::reset_untyped_watermark(CPtr untyped_cptr) {
    const LookupResult lookup_result = lookup(untyped_cptr);
    if (!lookup_result.ok()) {
        return ErrorCode::LookupFailed;
    }
    const Capability* capability = find_capability(lookup_result.cap_id);
    if (capability == nullptr || capability->type != CapabilityType::Untyped) {
        return ErrorCode::NotUntyped;
    }
    return reset_untyped_watermark(capability->untyped_id);
}

CapabilityInfo CapabilitySystem::capability(CapId id) const {
    CapabilityInfo info;
    const Capability* capability = find_capability(id);
    if (capability == nullptr) {
        return info;
    }
    info.id = capability->id;
    info.type = capability->type;
    info.rights = capability->rights;
    info.badge = capability->badge;
    info.cnode_id = capability->cnode_id;
    info.slot = capability->slot;
    info.parent = capability->parent;
    info.object_id = capability->object_id;
    info.untyped_id = capability->untyped_id;
    info.alive = capability->alive;
    return info;
}

CNodeInfo CapabilitySystem::cnode(CNodeId id) const {
    CNodeInfo info;
    const CNode* node = find_cnode(id);
    if (node == nullptr) {
        return info;
    }
    info.id = node->id;
    info.config = node->config;
    info.slot_count = node->slots.size();
    for (CapId cap_id : node->slots) {
        if (cap_id != kInvalidId) {
            info.occupied_slots += 1;
        }
    }
    return info;
}

UntypedInfo CapabilitySystem::untyped(UntypedId id) const {
    UntypedInfo info;
    const UntypedObject* untyped = find_untyped(id);
    if (untyped == nullptr) {
        return info;
    }
    info.id = untyped->id;
    info.physical_base = untyped->physical_base;
    info.size_bits = untyped->size_bits;
    info.size_bytes = untyped->size_bytes;
    info.free_index = untyped->free_index;
    info.all_child_objects_revoked = untyped_watermark_reclaimable(id);
    return info;
}

std::vector<CapId> CapabilitySystem::derivation_descendants(CapId id) const {
    std::vector<CapId> descendants;
    const Capability* root = find_capability(id);
    if (root == nullptr) {
        return descendants;
    }
    std::vector<CapId> stack = root->children;
    std::vector<CapId> seen;
    while (!stack.empty()) {
        const CapId current = stack.back();
        stack.pop_back();
        if (std::find(seen.begin(), seen.end(), current) != seen.end()) {
            continue;
        }
        seen.push_back(current);
        descendants.push_back(current);
        const Capability* capability = find_capability(current);
        if (capability != nullptr) {
            stack.insert(stack.end(), capability->children.begin(),
                          capability->children.end());
        }
    }
    return descendants;
}

IntegrityReport CapabilitySystem::verify_integrity() const {
    IntegrityReport report;

    if (root_ != kInvalidId && find_cnode(root_) == nullptr) {
        report.ok = false;
        report.issues.push_back("Root CNode is missing");
    }

    for (const CNode& node : c_nodes_) {
        if (!node.config.valid()) {
            report.ok = false;
            report.issues.push_back("CNode " + std::to_string(node.id) +
                                    " has invalid configuration");
        }
        if (node.slots.size() != node.config.slot_count()) {
            report.ok = false;
            report.issues.push_back("CNode " + std::to_string(node.id) +
                                     " slot vector size does not match radix");
        }
        for (SlotIndex slot = 0; slot < node.slots.size(); ++slot) {
            const CapId cap_id = node.slots[static_cast<std::size_t>(slot)];
            if (cap_id == kInvalidId) {
                continue;
            }
            const Capability* capability = find_capability(cap_id);
            if (capability == nullptr) {
                report.ok = false;
                report.issues.push_back("CNode " + std::to_string(node.id) +
                                        " slot " + std::to_string(slot) +
                                        " references missing capability");
                continue;
            }
            if (!capability->alive) {
                report.ok = false;
                report.issues.push_back("CNode " + std::to_string(node.id) +
                                        " slot " + std::to_string(slot) +
                                        " references revoked capability");
            }
            if (capability->cnode_id != node.id || capability->slot != slot) {
                report.ok = false;
                report.issues.push_back("Capability " +
                                        std::to_string(cap_id) +
                                        " location does not match its slot");
            }
        }
    }

    for (const Capability& capability : capabilities_) {
        if (!capability.alive) {
            continue;
        }
        const CNode* owner = find_cnode(capability.cnode_id);
        if (owner == nullptr || capability.slot >= owner->slots.size() ||
            owner->slots[static_cast<std::size_t>(capability.slot)] !=
                capability.id) {
            report.ok = false;
            report.issues.push_back("Alive capability " +
                                    std::to_string(capability.id) +
                                    " is not reachable from its recorded slot");
        }
        if (capability.parent != kInvalidId) {
            const Capability* parent = find_capability(capability.parent);
            if (parent == nullptr || !parent->alive) {
                report.ok = false;
                report.issues.push_back("Capability " +
                                        std::to_string(capability.id) +
                                        " has a missing or revoked CDT parent");
            } else if (std::find(parent->children.begin(), parent->children.end(),
                                 capability.id) == parent->children.end()) {
                report.ok = false;
                report.issues.push_back("CDT edge from parent " +
                                        std::to_string(capability.parent) +
                                        " to capability " +
                                        std::to_string(capability.id) +
                                        " is missing");
            }
        }
    }

    for (const UntypedObject& untyped : untypeds_) {
        if (untyped.size_bits >= 64 ||
            untyped.size_bytes != (std::uint64_t{1} << untyped.size_bits)) {
            report.ok = false;
            report.issues.push_back("Untyped " + std::to_string(untyped.id) +
                                    " has a non-power-of-two size");
        }
        if (untyped.free_index > untyped.size_bytes) {
            report.ok = false;
            report.issues.push_back("Untyped " + std::to_string(untyped.id) +
                                    " watermark exceeds size");
        }
        std::vector<Allocation> live_allocations;
        for (const Allocation& allocation : untyped.allocations) {
            if (allocation.offset > untyped.size_bytes ||
                allocation.size > untyped.size_bytes - allocation.offset) {
                report.ok = false;
                report.issues.push_back("Untyped " + std::to_string(untyped.id) +
                                        " allocation range overflows");
            }
            if (!allocation.revoked) {
                live_allocations.push_back(allocation);
                const Capability* root = find_capability(allocation.root_capability);
                if (root == nullptr || !root->alive) {
                    report.ok = false;
                    report.issues.push_back("Untyped " +
                                            std::to_string(untyped.id) +
                                            " has a live allocation with dead root capability");
                }
            }
        }
        for (std::size_t i = 0; i < live_allocations.size(); ++i) {
            for (std::size_t j = i + 1; j < live_allocations.size(); ++j) {
                const Allocation& a = live_allocations[i];
                const Allocation& b = live_allocations[j];
                const bool overlaps =
                    a.offset < b.offset + b.size &&
                    b.offset < a.offset + a.size;
                if (overlaps) {
                    report.ok = false;
                    report.issues.push_back("Live Untyped allocations overlap");
                }
            }
        }
    }

    for (const KernelObject& object : objects_) {
        const UntypedObject* untyped = find_untyped(object.untyped_id);
        if (untyped == nullptr) {
            report.ok = false;
            report.issues.push_back("Object " + std::to_string(object.id) +
                                    " references missing Untyped");
            continue;
        }
        if (object.offset > untyped->size_bytes ||
            object.size > untyped->size_bytes - object.offset) {
            report.ok = false;
            report.issues.push_back("Object " + std::to_string(object.id) +
                                    " is outside its Untyped");
        }
    }

    return report;
}

} // namespace gsb
