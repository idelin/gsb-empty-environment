#include "sh4_mmu/sh4_mmu.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace sh4mmu {

const char* fault_code_name(FaultCode code) noexcept {
    switch (code) {
    case FaultCode::None:
        return "NONE";
    case FaultCode::TlbMiss:
        return "TLB_MISS";
    case FaultCode::TlbMultiHit:
        return "TLB_MULTI_HIT";
    case FaultCode::InvalidTlbEntry:
        return "INVALID_TLB_ENTRY";
    case FaultCode::KernelAddressViolation:
        return "ADDRESS_SPACE_VIOLATION";
    case FaultCode::PermissionDenied:
        return "TLB_PROTECTION_VIOLATION";
    case FaultCode::InitialWriteFault:
        return "INITIAL_PAGE_WRITE";
    case FaultCode::StoreQueuePrivilegeViolation:
        return "SQ_PRIVILEGE_VIOLATION";
    case FaultCode::StoreQueueProtectionViolation:
        return "SQ_PROTECTION_VIOLATION";
    case FaultCode::PhysicalMemoryFault:
        return "PHYSICAL_MEMORY_FAULT";
    case FaultCode::InvalidAccess:
        return "INVALID_ACCESS";
    case FaultCode::TransactionRolledBack:
        return "TRANSACTION_ROLLED_BACK";
    }
    return "UNKNOWN_FAULT";
}

bool is_store_queue_range(u32 address, std::size_t length) noexcept {
    if (length == 0) return false;
    const u64 begin = static_cast<u64>(address);
    const u64 end = begin + static_cast<u64>(length);
    return begin >= STORE_QUEUE_BASE && end <= static_cast<u64>(STORE_QUEUE_END) + 1ULL;
}

FlatPhysicalMemory::FlatPhysicalMemory(u32 base_address, std::size_t size)
    : base_(base_address), bytes_(size) {
    if (static_cast<u64>(base_) + bytes_.size() > 0x100000000ULL) {
        throw std::invalid_argument("FlatPhysicalMemory range exceeds 32-bit address space");
    }
}

bool FlatPhysicalMemory::contains(u32 address, std::size_t length) const noexcept {
    if (length == 0) return true;
    const u64 begin = static_cast<u64>(address);
    const u64 end = begin + static_cast<u64>(length);
    const u64 memory_begin = static_cast<u64>(base_);
    const u64 memory_end = memory_begin + bytes_.size();
    return begin >= memory_begin && end <= memory_end;
}

bool FlatPhysicalMemory::read_physical(u32 address, void* destination, std::size_t length,
                                       Fault* fault) {
    if (length == 0) return true;
    if (destination == nullptr) {
        if (fault != nullptr) {
            *fault = Fault{FaultCode::InvalidAccess, address, static_cast<u32>(length), 0, -1, {},
                            "null read destination"};
        }
        return false;
    }
    if (!contains(address, length)) {
        if (fault != nullptr) {
            *fault = Fault{FaultCode::PhysicalMemoryFault, address, static_cast<u32>(length),
                           address, -1, {}, "physical read outside backing memory"};
        }
        return false;
    }
    std::memcpy(destination, bytes_.data() + (address - base_), length);
    return true;
}

bool FlatPhysicalMemory::write_physical(u32 address, const void* source, std::size_t length,
                                       Fault* fault) {
    if (length == 0) return true;
    if (source == nullptr) {
        if (fault != nullptr) {
            *fault = Fault{FaultCode::InvalidAccess, address, static_cast<u32>(length), 0, -1, {},
                            "null write source"};
        }
        return false;
    }
    if (!contains(address, length)) {
        if (fault != nullptr) {
            *fault = Fault{FaultCode::PhysicalMemoryFault, address, static_cast<u32>(length),
                           address, -1, {}, "physical write outside backing memory"};
        }
        return false;
    }
    std::memcpy(bytes_.data() + (address - base_), source, length);
    return true;
}

MmuEngine::MmuEngine(IPhysicalMemory* memory) noexcept : memory_(memory) {}

void MmuEngine::set_memory(IPhysicalMemory* memory) noexcept {
    memory_ = memory;
}

void MmuEngine::set_control_bit(u32 mask, bool enabled) noexcept {
    if (enabled) {
        mmucr_ |= mask;
    } else {
        mmucr_ &= ~mask;
    }
}

void MmuEngine::write_mmucr(u32 value) {
    const bool invalidate = (value & MMUCR_TI) != 0;
    mmucr_ = value & ~MMUCR_TI;
    if (invalidate) {
        invalidate_all_tlb();
    }
}

void MmuEngine::invalidate_utlb() {
    for (TlbEntry& entry : utlb_) entry = TlbEntry{};
    utlb_replace_index_ = 0;
}

void MmuEngine::invalidate_itlb() {
    for (TlbEntry& entry : itlb_) entry = TlbEntry{};
    itlb_replace_index_ = 0;
}

void MmuEngine::invalidate_all_tlb() {
    invalidate_utlb();
    invalidate_itlb();
}

size_t MmuEngine::load_current_registers_to_utlb() {
    return add_utlb(pteh_, ptel_);
}

int MmuEngine::qacr_index(int index) {
    return index == 1 ? 1 : 0;
}

void MmuEngine::write_qacr(int index, u32 value) {
    qacr_[qacr_index(index)].write_raw(value);
}

u32 MmuEngine::qacr_raw(int index) const {
    return qacr_[qacr_index(index)].raw();
}

size_t MmuEngine::add_utlb(u32 pteh_value, u32 ptel_value) {
    const size_t index = utlb_replace_index_;
    utlb_[index] = TlbEntry{pteh_value, ptel_value, next_sequence_++};
    utlb_replace_index_ = (index + 1) % UTLB_CAPACITY;
    return index;
}

size_t MmuEngine::add_itlb(u32 pteh_value, u32 ptel_value) {
    const size_t index = itlb_replace_index_;
    itlb_[index] = TlbEntry{pteh_value, ptel_value, next_sequence_++};
    itlb_replace_index_ = (index + 1) % ITLB_CAPACITY;
    return index;
}

void MmuEngine::add_protected_physical_range(u32 begin, u32 end) {
    protected_ranges_.push_back(ProtectedRange{begin, end});
}

bool MmuEngine::is_protected_physical(u32 address, std::size_t length) const {
    if (length == 0) return false;
    const u64 begin = static_cast<u64>(address);
    const u64 end = begin + static_cast<u64>(length);
    for (const ProtectedRange& range : protected_ranges_) {
        const u64 range_begin = static_cast<u64>(range.begin);
        const u64 range_end = static_cast<u64>(range.end);
        if (begin < range_end && end > range_begin) return true;
    }
    return false;
}

int MmuEngine::queue_index_for_address(u32 address) noexcept {
    return static_cast<int>((address >> 24) & 1u);
}

Fault MmuEngine::make_fault(FaultCode code, u32 address, const std::string& message) const {
    Fault fault;
    fault.code = code;
    fault.address = address;
    fault.message = message;
    return fault;
}

bool MmuEngine::check_virtual_range(u32 address, std::size_t length, Privilege privilege,
                                    Fault& fault) const {
    if (privilege != Privilege::User) return true;
    if (address < KERNEL_ADDRESS_BASE) return true;
    if (is_store_queue_range(address, length)) return true;

    fault.code = FaultCode::KernelAddressViolation;
    fault.address = address;
    fault.size = static_cast<u32>(std::min<std::size_t>(length, 0xFFFFFFFFu));
    fault.message = "ADDRESS_SPACE_VIOLATION: user mode cannot access SH-4 privileged address region";
    return false;
}

bool MmuEngine::check_protected_range(u32 physical_address, std::size_t length, Fault& fault) const {
    if (!is_protected_physical(physical_address, length)) return true;

    fault.code = FaultCode::StoreQueueProtectionViolation;
    fault.address = physical_address;
    fault.size = static_cast<u32>(length);
    fault.physical_address = physical_address;
        fault.message = "SQ_PROTECTION_VIOLATION: QACR store-queue target intersects a protected physical range";
    return false;
}

bool MmuEngine::authorize_entry(const TlbEntry& entry, AccessKind kind, Privilege privilege,
                                u32 address, Fault& fault) const {
    const u8 protection = static_cast<u8>((entry.ptel & PTEL_PR_MASK) >> 3);
    bool read_allowed = false;
    bool write_allowed = false;

    if (privilege == Privilege::Supervisor) {
        read_allowed = true;
        write_allowed = protection == 2 || protection == 3;
    } else {
        read_allowed = protection == 1 || protection == 3;
        write_allowed = protection == 3;
    }

    if (kind == AccessKind::InstructionFetch) {
        if (!read_allowed) {
            fault.code = FaultCode::PermissionDenied;
            fault.address = address;
            fault.message = "TLB_PROTECTION_VIOLATION: ITLB entry does not permit instruction fetch";
            return false;
        }
        return true;
    }

    const bool is_write = kind == AccessKind::Write || kind == AccessKind::StoreQueueFlush;
    if (is_write && !write_allowed) {
        fault.code = FaultCode::PermissionDenied;
        fault.address = address;
            fault.message = "TLB_PROTECTION_VIOLATION: PTEL.PR denies write access";
        return false;
    }
    if (!is_write && !read_allowed) {
        fault.code = FaultCode::PermissionDenied;
        fault.address = address;
        fault.message = "TLB_PROTECTION_VIOLATION: PTEL.PR denies read access";
        return false;
    }

    if (is_write && (entry.ptel & PTEL_D) == 0) {
        fault.code = FaultCode::InitialWriteFault;
        fault.address = address;
        fault.physical_address = 0;
        fault.message = "INITIAL_PAGE_WRITE: writable TLB page has D=0; initial page write exception required";
        return false;
    }
    return true;
}

Translation MmuEngine::lookup_translation(u32 virtual_address, AccessKind kind, Privilege privilege,
                                         u8 asid, TlbBank bank) const {
    Translation result;
    result.virtual_address = virtual_address;

    Fault range_fault;
    if (!check_virtual_range(virtual_address, 1, privilege, range_fault)) {
        result.fault = range_fault;
        return result;
    }

    const TlbEntry* table = bank == TlbBank::Unified ? utlb_.data() : itlb_.data();
    const std::size_t table_capacity = bank == TlbBank::Unified ? UTLB_CAPACITY : ITLB_CAPACITY;
    for (std::size_t index = 0; index < table_capacity; ++index) {
        const TlbEntry& entry = table[index];
        if ((entry.ptel & PTEL_V) == 0) continue;

        const PageSizeCode page_size = page_size_code_from_ptel(entry.ptel);
        const u32 mask = page_base_mask(page_size);
        if ((entry.pteh & mask) != (virtual_address & mask)) continue;

        const u8 entry_asid = static_cast<u8>(entry.pteh & PTEH_ASID_MASK);
        const bool asid_matches = sv_enabled() || (entry.ptel & PTEL_SH) != 0 || entry_asid == asid;
        if (!asid_matches) continue;

        result.match_indices.push_back(static_cast<int>(index));
    }

    result.match_count = static_cast<int>(result.match_indices.size());
    if (result.match_indices.empty()) {
        result.fault.code = FaultCode::TlbMiss;
        result.fault.address = virtual_address;
        result.fault.message = bank == TlbBank::Unified ? "UTLB translation miss"
                                                         : "ITLB translation miss";
        return result;
    }

    if (result.match_indices.size() >= 2) {
        result.fault.code = FaultCode::TlbMultiHit;
        result.fault.address = virtual_address;
        result.fault.tlb_indices = result.match_indices;
        result.fault.message = "TLB_MULTI_HIT: multiple valid TLB entries match one translation";
        return result;
    }

    const int index = result.match_indices.front();
    const TlbEntry& entry = table[static_cast<std::size_t>(index)];
    const PageSizeCode page_size = page_size_code_from_ptel(entry.ptel);
    const u32 mask = page_base_mask(page_size);
    const u32 offset_mask = page_size_bytes(page_size) - 1u;

    result.entry_index = index;
    result.entry = entry;
    result.page_size = page_size;
    result.physical_address = (entry.ptel & mask) | (virtual_address & offset_mask);

    if (!authorize_entry(entry, kind, privilege, virtual_address, result.fault)) {
        result.fault.tlb_index = index;
        result.fault.tlb_indices = result.match_indices;
        result.ok = false;
        return result;
    }

    result.ok = true;
    return result;
}

Translation MmuEngine::translate(u32 virtual_address, AccessKind kind, Privilege privilege,
                                 u8 asid, TlbBank bank) const {
    if (!at_enabled()) {
        (void)kind;
        (void)asid;
        Fault range_fault;
        if (!check_virtual_range(virtual_address, 1, privilege, range_fault)) {
            Translation blocked;
            blocked.fault = range_fault;
            return blocked;
        }
        Translation direct;
        direct.ok = true;
        direct.virtual_address = virtual_address;
        direct.physical_address = virtual_address;
        direct.page_size = PageSizeCode::FourKiloByte;
        return direct;
    }
    return lookup_translation(virtual_address, kind, privilege, asid, bank);
}

Translation MmuEngine::translate_data(u32 virtual_address, Privilege privilege, u8 asid) const {
    return translate(virtual_address, AccessKind::Read, privilege, asid, TlbBank::Unified);
}

Translation MmuEngine::translate_instruction(u32 virtual_address, Privilege privilege, u8 asid) const {
    return translate(virtual_address, AccessKind::InstructionFetch, privilege, asid,
                     TlbBank::Instruction);
}

ReadOutcome MmuEngine::read_with_bank(u32 virtual_address, std::size_t size, AccessKind kind,
                                      TlbBank bank, Privilege privilege, u8 asid) {
    ReadOutcome outcome;
    if (size == 0) {
        outcome.ok = true;
        return outcome;
    }
    if (static_cast<u64>(virtual_address) + size > 0x100000000ULL) {
        outcome.fault = make_fault(FaultCode::InvalidAccess, virtual_address, "access wraps 32-bit address space");
        return outcome;
    }
    if (memory_ == nullptr) {
        outcome.fault = make_fault(FaultCode::PhysicalMemoryFault, virtual_address, "no physical memory backend");
        return outcome;
    }

    std::vector<Segment> segments;
    std::vector<Translation> translations;
    u64 cursor = virtual_address;
    const u64 end = cursor + size;

    if (!at_enabled()) {
        while (cursor < end) {
            const u32 address = static_cast<u32>(cursor);
            const u64 page_end = (cursor & 0xFFFFF000ULL) + 4096ULL;
            const std::size_t chunk = static_cast<std::size_t>(std::min(end - cursor, page_end - cursor));
            Fault range_fault;
            if (!check_virtual_range(address, chunk, privilege, range_fault)) {
                outcome.fault = range_fault;
                return outcome;
            }
            segments.push_back(Segment{address, address, chunk, -1, PageSizeCode::FourKiloByte});
            cursor += chunk;
        }
    } else {
        while (cursor < end) {
            const u32 address = static_cast<u32>(cursor);
            Translation translation = lookup_translation(address, kind, privilege, asid, bank);
            if (!translation.ok) {
                outcome.fault = translation.fault;
                return outcome;
            }
            const u32 page_bytes = page_size_bytes(translation.page_size);
            const u64 page_end = (static_cast<u64>(address) & ~static_cast<u64>(page_bytes - 1u))
                                 + page_bytes;
            const std::size_t chunk = static_cast<std::size_t>(std::min(end - cursor, page_end - cursor));
            Fault range_fault;
            if (!check_virtual_range(address, chunk, privilege, range_fault)) {
                outcome.fault = range_fault;
                return outcome;
            }
            segments.push_back(Segment{address, translation.physical_address, chunk,
                                       translation.entry_index, translation.page_size});
            translations.push_back(std::move(translation));
            cursor += chunk;
        }
    }

    outcome.data.assign(size, 0);
    std::size_t data_offset = 0;
    for (const Segment& segment : segments) {
        Fault read_fault;
        if (!memory_->read_physical(segment.physical_address, outcome.data.data() + data_offset,
                                     segment.length, &read_fault)) {
            outcome.fault = read_fault;
            return outcome;
        }
        data_offset += segment.length;
    }

    if (!translations.empty()) outcome.translation = translations.front();
    outcome.ok = true;
    return outcome;
}

ReadOutcome MmuEngine::read(u32 virtual_address, std::size_t size, Privilege privilege, u8 asid) {
    return read_with_bank(virtual_address, size, AccessKind::Read, TlbBank::Unified, privilege, asid);
}

ReadOutcome MmuEngine::fetch(u32 virtual_address, std::size_t size, Privilege privilege, u8 asid) {
    return read_with_bank(virtual_address, size, AccessKind::InstructionFetch,
                           TlbBank::Instruction, privilege, asid);
}

WriteOutcome MmuEngine::write_normal(u32 virtual_address, const u8* data, std::size_t size,
                                     Privilege privilege, u8 asid) {
    WriteOutcome outcome;
    if (size == 0) {
        outcome.ok = true;
        return outcome;
    }
    if (data == nullptr) {
        outcome.fault = make_fault(FaultCode::InvalidAccess, virtual_address, "null write data");
        return outcome;
    }
    if (static_cast<u64>(virtual_address) + size > 0x100000000ULL) {
        outcome.fault = make_fault(FaultCode::InvalidAccess, virtual_address, "access wraps 32-bit address space");
        return outcome;
    }
    if (memory_ == nullptr) {
        outcome.fault = make_fault(FaultCode::PhysicalMemoryFault, virtual_address, "no physical memory backend");
        return outcome;
    }

    std::vector<Segment> segments;
    std::vector<Translation> translations;
    u64 cursor = virtual_address;
    const u64 end = cursor + size;

    if (!at_enabled()) {
        while (cursor < end) {
            const u32 address = static_cast<u32>(cursor);
            const u64 page_end = (cursor & 0xFFFFF000ULL) + 4096ULL;
            const std::size_t chunk = static_cast<std::size_t>(std::min(end - cursor, page_end - cursor));
            Fault range_fault;
            if (!check_virtual_range(address, chunk, privilege, range_fault)) {
                outcome.fault = range_fault;
                return outcome;
            }
            segments.push_back(Segment{address, address, chunk, -1, PageSizeCode::FourKiloByte});
            cursor += chunk;
        }
    } else {
        while (cursor < end) {
            const u32 address = static_cast<u32>(cursor);
            Translation translation = lookup_translation(address, AccessKind::Write, privilege, asid,
                                                          TlbBank::Unified);
            if (!translation.ok) {
                outcome.fault = translation.fault;
                return outcome;
            }
            const u32 page_bytes = page_size_bytes(translation.page_size);
            const u64 page_end = (static_cast<u64>(address) & ~static_cast<u64>(page_bytes - 1u))
                                 + page_bytes;
            const std::size_t chunk = static_cast<std::size_t>(std::min(end - cursor, page_end - cursor));
            Fault range_fault;
            if (!check_virtual_range(address, chunk, privilege, range_fault)) {
                outcome.fault = range_fault;
                return outcome;
            }
            segments.push_back(Segment{address, translation.physical_address, chunk,
                                       translation.entry_index, translation.page_size});
            translations.push_back(std::move(translation));
            cursor += chunk;
        }
    }

    std::vector<std::vector<u8>> snapshots(segments.size());
    for (std::size_t index = 0; index < segments.size(); ++index) {
        snapshots[index].resize(segments[index].length);
        Fault snapshot_fault;
        if (!memory_->read_physical(segments[index].physical_address, snapshots[index].data(),
                                    segments[index].length, &snapshot_fault)) {
            outcome.fault = snapshot_fault;
            return outcome;
        }
    }

    std::size_t data_offset = 0;
    for (std::size_t index = 0; index < segments.size(); ++index) {
        Fault write_fault;
        if (!memory_->write_physical(segments[index].physical_address, data + data_offset,
                                     segments[index].length, &write_fault)) {
            for (std::size_t rollback = 0; rollback <= index; ++rollback) {
                memory_->write_physical(segments[rollback].physical_address, snapshots[rollback].data(),
                                        segments[rollback].length, nullptr);
            }
            outcome.fault = write_fault.ok()
                                ? make_fault(FaultCode::TransactionRolledBack, virtual_address,
                                             "cross-page write transaction rolled back")
                                : write_fault;
            if (!write_fault.ok()) {
                outcome.fault.code = FaultCode::TransactionRolledBack;
                outcome.fault.message = "cross-page write transaction rolled back after physical write failure";
            }
            return outcome;
        }
        data_offset += segments[index].length;
    }

    outcome.segments = std::move(translations);
    outcome.bytes = size;
    outcome.ok = true;
    return outcome;
}

WriteOutcome MmuEngine::write(u32 virtual_address, const void* data, std::size_t size,
                              Privilege privilege, u8 asid) {
    if (is_store_queue_range(virtual_address, size)) {
        return write_store_queue(virtual_address, data, size, privilege, asid);
    }
    return write_normal(virtual_address, static_cast<const u8*>(data), size, privilege, asid);
}

WriteOutcome MmuEngine::write_store_queue(u32 sq_address, const void* data, std::size_t size,
                                         Privilege privilege, u8 asid) {
    (void)asid;
    WriteOutcome outcome;
    outcome.segments.clear();

    if (!is_store_queue_range(sq_address, size)) {
        outcome.fault = make_fault(FaultCode::InvalidAccess, sq_address,
                                   "address is outside the Store Queue window");
        return outcome;
    }
    if (size == 0) {
        outcome.ok = true;
        return outcome;
    }
    if (data == nullptr) {
        outcome.fault = make_fault(FaultCode::InvalidAccess, sq_address, "null Store Queue write data");
        return outcome;
    }
    if (privilege == Privilege::User && sqmd_enabled()) {
        outcome.fault = make_fault(FaultCode::StoreQueuePrivilegeViolation, sq_address,
                                   "SQ_PRIVILEGE_VIOLATION: MMUCR.SQMD=1 permits Store Queue writes in supervisor mode only");
        return outcome;
    }

    const int queue_index = queue_index_for_address(sq_address);
    const u32 byte_offset = sq_address & (STORE_QUEUE_BURST_BYTES - 1u);
    if (static_cast<u64>(byte_offset) + size > STORE_QUEUE_BURST_BYTES) {
        outcome.fault = make_fault(FaultCode::InvalidAccess, sq_address,
                                   "Store Queue write crosses a 32-byte queue slot");
        return outcome;
    }

    StoreQueue& queue = store_queues_[static_cast<std::size_t>(queue_index)];
    std::memcpy(queue.bytes.data() + byte_offset, data, size);
    queue.dirty = true;
    outcome.bytes = size;
    outcome.ok = true;
    return outcome;
}

PrefetchOutcome MmuEngine::execute_pref(u32 sq_address, Privilege privilege, u8 asid,
                                       const u8* burst32) {
    PrefetchOutcome outcome;
    outcome.sq_address = sq_address;

    if (!is_store_queue_address(sq_address)) {
        outcome.fault = make_fault(FaultCode::InvalidAccess, sq_address,
                                   "PREF target is outside the Store Queue window");
        return outcome;
    }

    const int queue_index = queue_index_for_address(sq_address);
    outcome.queue_index = queue_index;

    if (privilege == Privilege::User && sqmd_enabled()) {
        outcome.fault = make_fault(FaultCode::StoreQueuePrivilegeViolation, sq_address,
                                   "SQ_PRIVILEGE_VIOLATION: MMUCR.SQMD=1 blocks user-mode Store Queue PREF");
        return outcome;
    }
    if (memory_ == nullptr) {
        outcome.fault = make_fault(FaultCode::PhysicalMemoryFault, sq_address,
                                   "no physical memory backend for PREF burst");
        return outcome;
    }

    std::array<u8, STORE_QUEUE_BURST_BYTES> burst{};
    if (burst32 != nullptr) {
        std::memcpy(burst.data(), burst32, STORE_QUEUE_BURST_BYTES);
    } else {
        burst = store_queues_[static_cast<std::size_t>(queue_index)].bytes;
    }

    u32 physical_target = 0;
    if (at_enabled()) {
        Translation translation = lookup_translation(sq_address, AccessKind::StoreQueueFlush,
                                                     privilege, asid, TlbBank::Unified);
        outcome.match_indices = translation.match_indices;
        if (!translation.ok) {
            outcome.fault = translation.fault;
            return outcome;
        }
        physical_target = translation.physical_address;
    } else {
        physical_target = qacr_[static_cast<std::size_t>(queue_index)].physical_area_base();
        Fault protection_fault;
        if (!check_protected_range(physical_target, STORE_QUEUE_BURST_BYTES, protection_fault)) {
            outcome.fault = protection_fault;
            return outcome;
        }
    }

    Fault write_fault;
    if (!memory_->write_physical(physical_target, burst.data(), STORE_QUEUE_BURST_BYTES, &write_fault)) {
        outcome.fault = write_fault;
        if (outcome.fault.code == FaultCode::None) {
            outcome.fault = make_fault(FaultCode::PhysicalMemoryFault, physical_target,
                                       "PREF 32-byte burst write failed");
        }
        return outcome;
    }

    if (burst32 == nullptr) {
        store_queues_[static_cast<std::size_t>(queue_index)].dirty = false;
    }

    outcome.physical_target = physical_target;
    outcome.bytes = STORE_QUEUE_BURST_BYTES;
    outcome.ok = true;
    return outcome;
}

std::array<u8, STORE_QUEUE_BURST_BYTES> MmuEngine::queue_bytes(int queue_index) const {
    return store_queues_[static_cast<std::size_t>(qacr_index(queue_index))].bytes;
}

bool MmuEngine::queue_dirty(int queue_index) const {
    return store_queues_[static_cast<std::size_t>(qacr_index(queue_index))].dirty;
}

void MmuEngine::clear_store_queues() noexcept {
    for (StoreQueue& queue : store_queues_) {
        queue.bytes.fill(0);
        queue.dirty = false;
    }
}

} // namespace sh4mmu
