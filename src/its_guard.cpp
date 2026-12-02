#include "its_guard/its_guard.hpp"

#include <limits>
#include <utility>

namespace its_guard {

namespace {

std::uint64_t bit_mask(unsigned high_bit, unsigned low_bit) {
    if (high_bit < low_bit) {
        return 0;
    }
    const unsigned width = high_bit - low_bit + 1U;
    if (width == 64U) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return ((std::uint64_t{1} << width) - std::uint64_t{1}) << low_bit;
}

std::uint64_t extract_field(std::uint64_t word, unsigned shift, unsigned width) {
    if (width == 0U || width > 64U) {
        return 0;
    }
    if (width == 64U) {
        return word >> shift;
    }
    return (word >> shift) & ((std::uint64_t{1} << width) - std::uint64_t{1});
}

std::uint64_t load_le64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (unsigned byte = 0; byte < 8U; ++byte) {
        value |= static_cast<std::uint64_t>(data[byte]) << (byte * 8U);
    }
    return value;
}

bool checked_interval_end(Address base, std::uint64_t size, Address& end) {
    if (size > std::numeric_limits<Address>::max() - base) {
        return false;
    }
    end = base + size;
    return true;
}

std::uint64_t align_up_power_of_two(std::uint64_t value, std::uint64_t alignment) {
    const std::uint64_t mask = alignment - std::uint64_t{1};
    return (value + mask) & ~mask;
}

PhysicalInterval page_aligned_interval(Address base, std::uint64_t bytes,
                                       std::uint64_t page_size) {
    const Address begin = base & ~(page_size - std::uint64_t{1});
    Address exact_end = base;
    if (!checked_interval_end(base, bytes, exact_end)) {
        return {begin, std::numeric_limits<Address>::max()};
    }
    const Address end = align_up_power_of_two(exact_end, page_size);
    return {begin, end};
}

} // namespace

void Report::add(Finding finding) {
    findings_.push_back(std::move(finding));
}

void Report::add(Severity severity, Code code, std::string message,
                 std::uint32_t index, Address address, TenantId tenant,
                 DeviceId device_id, EventId event_id, std::uint32_t intid) {
    Finding finding;
    finding.severity = severity;
    finding.code = code;
    finding.message = std::move(message);
    finding.index = index;
    finding.address = address;
    finding.tenant = tenant;
    finding.device_id = device_id;
    finding.event_id = event_id;
    finding.intid = intid;
    findings_.push_back(std::move(finding));
}

void Report::error(Code code, std::string message, std::uint32_t index,
                   Address address, TenantId tenant, DeviceId device_id,
                   EventId event_id, std::uint32_t intid) {
    add(Severity::Error, code, std::move(message), index, address, tenant,
        device_id, event_id, intid);
}

void Report::warning(Code code, std::string message, std::uint32_t index,
                    Address address, TenantId tenant, DeviceId device_id,
                    EventId event_id, std::uint32_t intid) {
    add(Severity::Warning, code, std::move(message), index, address, tenant,
        device_id, event_id, intid);
}

bool Report::has_code(Code code) const {
    for (const Finding& finding : findings_) {
        if (finding.code == code) {
            return true;
        }
    }
    return false;
}

bool Report::has_errors() const {
    for (const Finding& finding : findings_) {
        if (finding.severity == Severity::Error) {
            return true;
        }
    }
    return false;
}

bool Report::has_warnings() const {
    for (const Finding& finding : findings_) {
        if (finding.severity == Severity::Warning) {
            return true;
        }
    }
    return false;
}

std::string Report::to_string() const {
    std::string output;
    for (const Finding& finding : findings_) {
        output += severity_name(finding.severity);
        output += ' ';
        output += code_name(finding.code);
        if (finding.index != kNoCommandIndex) {
            output += " index=" + std::to_string(finding.index);
        }
        output += ": ";
        output += finding.message;
        output += '\n';
    }
    return output;
}

void MemoryMap::add(const MemoryRange& range) {
    ranges_.push_back(range);
}

const MemoryRange* MemoryMap::find(Address address) const {
    for (const MemoryRange& range : ranges_) {
        if (range.size != 0 && address >= range.base &&
            address - range.base < range.size) {
            return &range;
        }
    }
    return nullptr;
}

bool MemoryMap::intersects_tenant_writable(const PhysicalInterval& interval,
                                            TenantId tenant) const {
    for (const MemoryRange& range : ranges_) {
        if (range.kind != MemoryKind::TenantWritable || range.size == 0) {
            continue;
        }
        if (tenant != kInvalidTenant && range.tenant != kInvalidTenant &&
            range.tenant != tenant) {
            continue;
        }
        Address range_end = range.base;
        if (!checked_interval_end(range.base, range.size, range_end)) {
            continue;
        }
        if (intervals_overlap(interval, {range.base, range_end})) {
            return true;
        }
    }
    return false;
}

const char* code_name(Code code) {
    switch (code) {
    case Code::Ok: return "Ok";
    case Code::MalformedCommand: return "MALFORMED_COMMAND";
    case Code::UnsupportedCommand: return "UNSUPPORTED_COMMAND";
    case Code::BaserNotValid: return "BASER_NOT_VALID";
    case Code::BaserTypeMismatch: return "BASER_TYPE_MISMATCH";
    case Code::BaserInvalidPageSize: return "BASER_INVALID_PAGE_SIZE";
    case Code::BaserInvalidEntrySize: return "BASER_INVALID_ENTRY_SIZE";
    case Code::BaserAlignment: return "BASER_ALIGNMENT";
    case Code::BaserAddressOutOfRange: return "BASER_ADDRESS_OUT_OF_RANGE";
    case Code::BaserTableInTenantMemory: return "BASER_TABLE_IN_TENANT_MEMORY";
    case Code::DeviceNotAssigned: return "DEVICE_NOT_ASSIGNED";
    case Code::DeviceTenantConflict: return "DEVICE_TENANT_CONFLICT";
    case Code::DeviceTableDuplicate: return "DEVICE_TABLE_DUPLICATE";
    case Code::DeviceSizeTooLarge: return "DEVICE_SIZE_TOO_LARGE";
    case Code::DeviceTableMissing: return "DEVICE_TABLE_MISSING";
    case Code::IttAlignment: return "ITT_ALIGNMENT";
    case Code::IttAddressOutOfRange: return "ITT_ADDRESS_OUT_OF_RANGE";
    case Code::IttOverlap: return "ITT_OVERLAP";
    case Code::IttInTenantWritableMemory: return "ITT_IN_TENANT_WRITABLE_MEMORY";
    case Code::EventIdOutOfRange: return "EVENT_ID_OUT_OF_RANGE";
    case Code::CollectionNotAssigned: return "COLLECTION_NOT_ASSIGNED";
    case Code::CollectionTenantConflict: return "COLLECTION_TENANT_CONFLICT";
    case Code::CollectionTargetConflict: return "COLLECTION_TARGET_CONFLICT";
    case Code::CollectionTableDuplicate: return "COLLECTION_TABLE_DUPLICATE";
    case Code::RedistributorNotAllowed: return "REDISTRIBUTOR_NOT_ALLOWED";
    case Code::LpiIdTooLow: return "LPI_ID_TOO_LOW";
    case Code::LpiIdTooHigh: return "LPI_ID_TOO_HIGH";
    case Code::LpiOutsideQuota: return "LPI_OUTSIDE_QUOTA";
    case Code::TenantPolicyMissing: return "TENANT_POLICY_MISSING";
    case Code::PintidOwnerConflict: return "PINTID_OWNER_CONFLICT";
    case Code::MappingNotFound: return "MAPPING_NOT_FOUND";
    case Code::MissingSyncBarrier: return "MISSING_SYNC_BARRIER";
    case Code::VpeNotAssigned: return "VPE_NOT_ASSIGNED";
    case Code::VpeTenantConflict: return "VPE_TENANT_CONFLICT";
    case Code::VptAlignment: return "VPT_ALIGNMENT";
    case Code::VptOverlap: return "VPT_OVERLAP";
    case Code::VpropBaserInvalid: return "VPROP_BASER_INVALID";
    case Code::PendingTableAlignment: return "PENDING_TABLE_ALIGNMENT";
    case Code::PendingTableOutOfBounds: return "PENDING_TABLE_OUT_OF_BOUNDS";
    case Code::InternalError: return "INTERNAL_ERROR";
    }
    return "UNKNOWN_CODE";
}

const char* severity_name(Severity severity) {
    switch (severity) {
    case Severity::Info: return "INFO";
    case Severity::Warning: return "WARNING";
    case Severity::Error: return "ERROR";
    }
    return "UNKNOWN";
}

const char* command_kind_name(CommandKind kind) {
    switch (kind) {
    case CommandKind::None: return "NONE";
    case CommandKind::MovI: return "MOVI";
    case CommandKind::Int: return "INT";
    case CommandKind::Clear: return "CLEAR";
    case CommandKind::Sync: return "SYNC";
    case CommandKind::MapD: return "MAPD";
    case CommandKind::MapC: return "MAPC";
    case CommandKind::MapTi: return "MAPTI";
    case CommandKind::MapApi: return "MAPI";
    case CommandKind::Inv: return "INV";
    case CommandKind::InvAll: return "INVALL";
    case CommandKind::MovAll: return "MOVALL";
    case CommandKind::Discard: return "DISCARD";
    case CommandKind::VMovI: return "VMOVI";
    case CommandKind::VSync: return "VSYNC";
    case CommandKind::VMApp: return "VMAPP";
    case CommandKind::VMapTi: return "VMAPTI";
    case CommandKind::VMapApi: return "VMAPI";
    case CommandKind::VInv: return "VINV";
    case CommandKind::VInvAll: return "VINVALL";
    case CommandKind::Unknown: return "UNKNOWN";
    }
    return "UNKNOWN";
}

CommandKind command_kind_from_opcode(std::uint8_t opcode) {
    switch (opcode) {
    case 0x01U: return CommandKind::MovI;
    case 0x03U: return CommandKind::Int;
    case 0x04U: return CommandKind::Clear;
    case 0x05U: return CommandKind::Sync;
    case 0x08U: return CommandKind::MapD;
    case 0x09U: return CommandKind::MapC;
    case 0x0aU: return CommandKind::MapTi;
    case 0x0bU: return CommandKind::MapApi;
    case 0x0cU: return CommandKind::Inv;
    case 0x0dU: return CommandKind::InvAll;
    case 0x0eU: return CommandKind::MovAll;
    case 0x0fU: return CommandKind::Discard;
    case 0x21U: return CommandKind::VMovI;
    case 0x25U: return CommandKind::VSync;
    case 0x29U: return CommandKind::VMApp;
    case 0x2aU: return CommandKind::VMapTi;
    case 0x2bU: return CommandKind::VMapApi;
    case 0x2cU: return CommandKind::VInv;
    case 0x2dU: return CommandKind::VInvAll;
    default: return CommandKind::Unknown;
    }
}

std::uint8_t opcode_for_command(CommandKind kind) {
    switch (kind) {
    case CommandKind::MovI: return 0x01U;
    case CommandKind::Int: return 0x03U;
    case CommandKind::Clear: return 0x04U;
    case CommandKind::Sync: return 0x05U;
    case CommandKind::MapD: return 0x08U;
    case CommandKind::MapC: return 0x09U;
    case CommandKind::MapTi: return 0x0aU;
    case CommandKind::MapApi: return 0x0bU;
    case CommandKind::Inv: return 0x0cU;
    case CommandKind::InvAll: return 0x0dU;
    case CommandKind::MovAll: return 0x0eU;
    case CommandKind::Discard: return 0x0fU;
    case CommandKind::VMovI: return 0x21U;
    case CommandKind::VSync: return 0x25U;
    case CommandKind::VMApp: return 0x29U;
    case CommandKind::VMapTi: return 0x2aU;
    case CommandKind::VMapApi: return 0x2bU;
    case CommandKind::VInv: return 0x2cU;
    case CommandKind::VInvAll: return 0x2dU;
    case CommandKind::None:
    case CommandKind::Unknown: return 0x00U;
    }
    return 0x00U;
}

BaserInfo decode_baser(std::uint32_t index, std::uint64_t raw) {
    BaserInfo info;
    info.index = index;
    info.raw = raw;
    info.valid = ((raw >> 63U) & 1ULL) != 0;
    info.type_raw = static_cast<std::uint32_t>((raw >> 56U) & 0x7ULL);
    switch (info.type_raw) {
    case 0U: info.type = TableType::None; break;
    case 1U: info.type = TableType::Device; break;
    case 2U: info.type = TableType::Vpe; break;
    case 3U: info.type = TableType::Cpu; break;
    case 4U: info.type = TableType::Collection; break;
    default: info.type = TableType::Unknown; break;
    }
    info.entry_size_bytes =
        static_cast<std::uint32_t>(((raw >> 48U) & 0x1fULL) + 1ULL);
    info.shareability = static_cast<std::uint32_t>((raw >> 10U) & 0x3ULL);
    info.page_size_code = static_cast<std::uint32_t>((raw >> 8U) & 0x3ULL);
    info.page_size = info.page_size_code == 0U ? kPageSize
                    : info.page_size_code == 1U ? 16384ULL
                    : info.page_size_code == 2U ? kVptAlignment : 0;
    info.pages = static_cast<std::uint32_t>((raw & 0xffULL) + 1ULL);
    if (info.page_size_code == 2U) {
        info.address = (raw & bit_mask(47U, 16U)) |
                       ((raw & bit_mask(15U, 12U)) << 36U);
    } else {
        info.address = raw & bit_mask(47U, 12U);
    }
    return info;
}

DeviceTableEntry decode_device_entry(std::uint64_t word, DteEncoding encoding) {
    DeviceTableEntry entry;
    entry.raw_word = word;
    if (encoding == DteEncoding::Auto) {
        const bool low_valid = (word & 1ULL) != 0;
        const bool high_valid = (word >> 63U) != 0;
        encoding = (high_valid && !low_valid)
                       ? DteEncoding::HighValidPacked
                       : DteEncoding::ArchitectedLowFields;
    }
    if (encoding == DteEncoding::ArchitectedLowFields) {
        entry.valid = (word & 1ULL) != 0;
        entry.size = static_cast<std::uint32_t>((word >> 1U) & 0x1fULL);
        const std::uint64_t encoded = extract_field(word, 6U, 44U);
        entry.itt_address = encoded << 8U;
    } else {
        entry.valid = (word >> 63U) != 0;
        entry.size = static_cast<std::uint32_t>(word & 0x1fULL);
        entry.itt_address = word & bit_mask(51U, 8U);
    }
    return entry;
}

CollectionTableEntry decode_collection_entry(std::uint64_t word) {
    CollectionTableEntry entry;
    entry.raw_word = word;
    entry.valid = (word & 1ULL) != 0;
    entry.target_address = static_cast<Address>((word >> 1U) & 0xffffULL);
    return entry;
}

VpeTableEntry decode_vpe_entry(std::uint64_t word) {
    VpeTableEntry entry;
    entry.raw_word = word;
    entry.valid = (word & 1ULL) != 0;
    entry.vpt_size_field = static_cast<std::uint32_t>((word >> 1U) & 0x1fULL);
    const std::uint64_t encoded_vpt = extract_field(word, 6U, 36U);
    entry.vpt_address = encoded_vpt << 16U;
    entry.rd_target = static_cast<Address>((word >> 42U) & 0xffffULL);
    return entry;
}

ItsCommand decode_command_block(const std::array<std::uint64_t, 4>& words) {
    ItsCommand command;
    command.raw_words = words;
    const std::uint8_t opcode =
        static_cast<std::uint8_t>(words[0] & 0xffULL);
    command.kind = command_kind_from_opcode(opcode);
    command.device_id = static_cast<DeviceId>((words[0] >> 32U) & 0xffffffffULL);
    command.event_id = static_cast<EventId>(words[1] & 0xffffffffULL);
    command.pintid = static_cast<std::uint32_t>((words[1] >> 32U) & 0xffffffffULL);
    command.collection_id =
        static_cast<CollectionId>(words[2] & 0xffffULL);
    command.valid = ((words[2] >> 63U) & 1ULL) != 0;
    command.target_address =
        static_cast<Address>((words[2] >> 16U) & 0xffffffffULL);

    switch (command.kind) {
    case CommandKind::MapD:
        command.size = static_cast<std::uint32_t>(words[1] & 0x1fULL);
        command.itt_address = extract_field(words[2], 8U, 44U) << 8U;
        command.valid = ((words[2] >> 63U) & 1ULL) != 0;
        break;
    case CommandKind::MapC:
    case CommandKind::Sync:
        command.collection_id =
            static_cast<CollectionId>(words[2] & 0xffffULL);
        command.target_address =
            static_cast<Address>((words[2] >> 16U) & 0xffffffffULL);
        command.valid = ((words[2] >> 63U) & 1ULL) != 0;
        break;
    case CommandKind::MapTi:
    case CommandKind::MapApi:
        command.event_id = static_cast<EventId>(words[1] & 0xffffffffULL);
        command.pintid =
            static_cast<std::uint32_t>((words[1] >> 32U) & 0xffffffffULL);
        command.collection_id =
            static_cast<CollectionId>(words[2] & 0xffffULL);
        break;
    case CommandKind::MovI:
    case CommandKind::Inv:
    case CommandKind::Discard:
        command.event_id = static_cast<EventId>(words[1] & 0xffffffffULL);
        if (command.kind == CommandKind::MovI) {
            command.collection_id =
                static_cast<CollectionId>(words[2] & 0xffffULL);
        }
        break;
    case CommandKind::VMApp:
        command.doorbell_intid =
            static_cast<std::uint32_t>(words[1] & 0xffffffffULL);
        command.vpe_id =
            static_cast<VpeId>((words[1] >> 32U) & 0xffffULL);
        command.target_address =
            static_cast<Address>((words[2] >> 16U) & bit_mask(35U, 0U));
        command.valid = ((words[2] >> 63U) & 1ULL) != 0;
        command.vpt_address = words[3] & bit_mask(51U, 16U);
        command.vpt_size_field =
            static_cast<std::uint32_t>(words[3] & 0x1fULL);
        break;
    case CommandKind::VMapTi:
    case CommandKind::VMapApi:
        command.device_id =
            static_cast<DeviceId>((words[0] >> 32U) & 0xffffffffULL);
        command.event_id = static_cast<EventId>(words[1] & 0xffffffffULL);
        command.vpe_id = static_cast<VpeId>((words[1] >> 32U) & 0xffffffffULL);
        command.virtual_intid =
            static_cast<std::uint32_t>(words[2] & 0xffffffffULL);
        command.doorbell_intid =
            static_cast<std::uint32_t>((words[2] >> 32U) & 0xffffffffULL);
        command.pintid = command.virtual_intid;
        break;
    default:
        break;
    }
    return command;
}

ItsCommand decode_command_bytes(const std::uint8_t* data, std::size_t length,
                                Report* report) {
    std::array<std::uint64_t, 4> words{};
    if (data == nullptr || length < kCommandBlockSize) {
        if (report != nullptr) {
            report->error(Code::MalformedCommand,
                          "ITS command block requires 32 bytes");
        }
        return decode_command_block(words);
    }
    for (unsigned word = 0; word < 4U; ++word) {
        words[word] = load_le64(data + static_cast<std::size_t>(word) * 8U);
    }
    return decode_command_block(words);
}

std::array<std::uint64_t, 4> encode_command_block(const ItsCommand& command) {
    std::array<std::uint64_t, 4> words{};
    const std::uint64_t opcode = opcode_for_command(command.kind);
    words[0] = opcode | (static_cast<std::uint64_t>(command.device_id) << 32U);

    switch (command.kind) {
    case CommandKind::MapD:
        words[1] |= static_cast<std::uint64_t>(command.size & 0x1fU);
        words[2] |= command.itt_address & bit_mask(51U, 8U);
        if (command.valid) {
            words[2] |= 1ULL << 63U;
        }
        break;
    case CommandKind::MapC:
        words[2] |= static_cast<std::uint64_t>(command.collection_id) & 0xffffULL;
        words[2] |= (command.target_address & bit_mask(31U, 0U)) << 16U;
        if (command.valid) {
            words[2] |= 1ULL << 63U;
        }
        break;
    case CommandKind::Sync:
        words[2] |= (command.target_address & bit_mask(31U, 0U)) << 16U;
        break;
    case CommandKind::MapTi:
    case CommandKind::MapApi:
        words[1] |= static_cast<std::uint64_t>(command.event_id);
        words[1] |= static_cast<std::uint64_t>(command.pintid) << 32U;
        words[2] |= static_cast<std::uint64_t>(command.collection_id) & 0xffffULL;
        break;
    case CommandKind::MovI:
        words[1] |= static_cast<std::uint64_t>(command.event_id);
        words[2] |= static_cast<std::uint64_t>(command.collection_id) & 0xffffULL;
        break;
    case CommandKind::Inv:
    case CommandKind::Discard:
        words[1] |= static_cast<std::uint64_t>(command.event_id);
        break;
    case CommandKind::VMApp:
        words[1] |= static_cast<std::uint64_t>(command.doorbell_intid);
        words[1] |= static_cast<std::uint64_t>(command.vpe_id & 0xffffU) << 32U;
        words[2] |= (command.target_address & bit_mask(35U, 0U)) << 16U;
        if (command.valid) {
            words[2] |= 1ULL << 63U;
        }
        words[3] |= command.vpt_address & bit_mask(51U, 16U);
        words[3] |= static_cast<std::uint64_t>(command.vpt_size_field & 0x1fU);
        break;
    case CommandKind::VMapTi:
    case CommandKind::VMapApi:
        words[1] |= static_cast<std::uint64_t>(command.event_id);
        words[1] |= static_cast<std::uint64_t>(command.vpe_id) << 32U;
        words[2] |= static_cast<std::uint64_t>(command.virtual_intid);
        words[2] |= static_cast<std::uint64_t>(command.doorbell_intid) << 32U;
        break;
    default:
        break;
    }
    return words;
}

std::uint64_t event_id_count(std::uint32_t size) {
    if (size > 31U) {
        return 0;
    }
    return std::uint64_t{1} << (static_cast<unsigned>(size) + 1U);
}

bool event_id_in_range(EventId event_id, std::uint32_t size) {
    const std::uint64_t count = event_id_count(size);
    return count != 0 && static_cast<std::uint64_t>(event_id) < count;
}

bool is_aligned(Address address, std::uint64_t alignment) {
    return alignment != 0 && (address & (alignment - 1U)) == 0;
}

bool intervals_overlap(const PhysicalInterval& left, const PhysicalInterval& right) {
    return left.begin < right.end && right.begin < left.end;
}

ItsGuard::ItsGuard(GuardOptions options) : options_(options) {}

void ItsGuard::set_memory_map(MemoryMap memory_map) {
    memory_map_ = std::move(memory_map);
}

void ItsGuard::add_tenant(TenantPolicy policy) {
    tenants_[policy.id] = std::move(policy);
}

bool ItsGuard::assign_device(TenantId tenant, DeviceId device) {
    auto it = device_owners_.find(device);
    if (it != device_owners_.end() && it->second != tenant) {
        return false;
    }
    device_owners_[device] = tenant;
    return true;
}

bool ItsGuard::assign_collection(TenantId tenant, CollectionId collection,
                                 Address target_address) {
    auto it = collection_owners_.find(collection);
    if (it != collection_owners_.end() && it->second.tenant != tenant) {
        return false;
    }
    collection_owners_[collection] = CollectionAssignment{tenant, target_address};
    return true;
}

bool ItsGuard::assign_vpe(TenantId tenant, VpeId vpe) {
    auto it = vpe_owners_.find(vpe);
    if (it != vpe_owners_.end() && it->second != tenant) {
        return false;
    }
    vpe_owners_[vpe] = tenant;
    return true;
}

Report ItsGuard::audit_baser(std::uint32_t index, std::uint64_t raw,
                             TableType expected) const {
    Report report;
    const BaserInfo baser = decode_baser(index, raw);
    if (!baser.valid) {
        report.error(Code::BaserNotValid,
                     "GITS_BASER" + std::to_string(index) + " Valid bit is clear",
                     index, baser.address);
    }
    if (baser.page_size_code == 3U || baser.page_size == 0) {
        report.error(Code::BaserInvalidPageSize,
                     "GITS_BASER" + std::to_string(index) +
                         " uses reserved Page_Size encoding",
                     index, baser.address);
    }
    if (expected != TableType::Auto && baser.type != expected) {
        report.error(Code::BaserTypeMismatch,
                     "GITS_BASER" + std::to_string(index) + " type " +
                         std::to_string(static_cast<unsigned>(baser.type_raw)) +
                         " does not match expected table type",
                     index, baser.address);
    }
    if (baser.address > kMaxPhysicalAddress) {
        report.error(Code::BaserAddressOutOfRange,
                     "GITS_BASER" + std::to_string(index) +
                         " physical address exceeds supported range",
                     index, baser.address);
    }
    if (baser.page_size != 0 && !is_aligned(baser.address, baser.page_size)) {
        report.error(Code::BaserAlignment,
                     "GITS_BASER" + std::to_string(index) +
                         " base address is not aligned to the configured page size",
                     index, baser.address);
    }
    Address table_end = baser.address;
    const std::uint64_t table_bytes =
        static_cast<std::uint64_t>(baser.pages) * baser.page_size;
    if (!checked_interval_end(baser.address, table_bytes, table_end)) {
        report.error(Code::BaserAddressOutOfRange,
                     "GITS_BASER" + std::to_string(index) + " table extent overflows",
                     index, baser.address);
    } else if (memory_map_.intersects_tenant_writable(
                   {baser.address, table_end}, kInvalidTenant)) {
        report.error(Code::BaserTableInTenantMemory,
                     "GITS_BASER" + std::to_string(index) +
                         " table region intersects tenant-writable memory",
                     index, baser.address);
    }
    return report;
}

Report ItsGuard::audit_device_table(
    const std::vector<DeviceTableEntry>& entries) const {
    Report report;
    std::map<DeviceId, PhysicalInterval> seen_pages;
    std::map<DeviceId, TenantId> seen_tenants;
    const std::uint64_t entry_bytes = options_.itt_entry_bytes == 0
                                          ? kArchitectedIteSize
                                          : options_.itt_entry_bytes;

    for (std::size_t row = 0; row < entries.size(); ++row) {
        const DeviceTableEntry& entry = entries[row];
        const std::uint32_t index = static_cast<std::uint32_t>(row);
        if (!entry.valid) {
            continue;
        }

        TenantId tenant = entry.tenant_id;
        const auto owner = device_owners_.find(entry.device_id);
        if (owner != device_owners_.end()) {
            if (tenant != kInvalidTenant && tenant != owner->second) {
                report.error(Code::DeviceTenantConflict,
                             "DeviceID " + std::to_string(entry.device_id) +
                                 " is assigned to tenant " +
                                 std::to_string(owner->second) +
                                 " but table entry claims tenant " +
                                 std::to_string(tenant),
                             index, entry.itt_address, tenant, entry.device_id);
            }
            tenant = owner->second;
        } else if (tenant == kInvalidTenant &&
                   options_.reject_unregistered_devices) {
            report.error(Code::DeviceNotAssigned,
                         "DeviceID " + std::to_string(entry.device_id) +
                             " has no tenant assignment",
                         index, entry.itt_address, kInvalidTenant, entry.device_id);
        }
        if (tenant != kInvalidTenant && tenants_.find(tenant) == tenants_.end()) {
            report.error(Code::TenantPolicyMissing,
                         "Tenant " + std::to_string(tenant) + " has no LPI policy",
                         index, entry.itt_address, tenant, entry.device_id);
        }
        if (seen_tenants.count(entry.device_id) != 0) {
            report.error(Code::DeviceTableDuplicate,
                         "DeviceID " + std::to_string(entry.device_id) +
                             " appears in multiple Device Table rows",
                         index, entry.itt_address, tenant, entry.device_id);
        }
        seen_tenants[entry.device_id] = tenant;

        if (entry.size > 31U ||
            static_cast<std::uint64_t>(entry.size) + 1U >
                static_cast<std::uint64_t>(options_.max_event_bits)) {
            report.error(Code::DeviceSizeTooLarge,
                         "DeviceID " + std::to_string(entry.device_id) +
                             " Size=" + std::to_string(entry.size) +
                             " exceeds EventID bit limit",
                         index, entry.itt_address, tenant, entry.device_id);
            continue;
        }
        if (!is_aligned(entry.itt_address, kDteIttAlignment)) {
            report.error(Code::IttAlignment,
                         "ITT_addr 0x" + std::to_string(entry.itt_address) +
                             " is not 256-byte aligned",
                         index, entry.itt_address, tenant, entry.device_id);
        }
        const std::uint64_t event_count = event_id_count(entry.size);
        std::uint64_t itt_bytes = 0;
        if (event_count == 0 || event_count >
                                     std::numeric_limits<std::uint64_t>::max() /
                                         entry_bytes) {
            report.error(Code::IttAddressOutOfRange,
                         "ITT extent for DeviceID " +
                             std::to_string(entry.device_id) + " overflows",
                         index, entry.itt_address, tenant, entry.device_id);
            continue;
        }
        itt_bytes = event_count * entry_bytes;
        Address itt_end = entry.itt_address;
        if (entry.itt_address > kMaxPhysicalAddress ||
            !checked_interval_end(entry.itt_address, itt_bytes, itt_end)) {
            report.error(Code::IttAddressOutOfRange,
                         "ITT for DeviceID " + std::to_string(entry.device_id) +
                             " escapes the physical address range",
                         index, entry.itt_address, tenant, entry.device_id);
            continue;
        }

        const PhysicalInterval page_interval =
            page_aligned_interval(entry.itt_address, itt_bytes, kPageSize);
        for (const auto& previous : seen_pages) {
            if (previous.first == entry.device_id) {
                continue;
            }
            if (intervals_overlap(previous.second, page_interval)) {
                report.error(Code::IttOverlap,
                             "ITT for DeviceID " +
                                 std::to_string(entry.device_id) +
                                 " overlaps ITT physical pages of DeviceID " +
                                 std::to_string(previous.first),
                             index, entry.itt_address, tenant, entry.device_id);
            }
        }
        seen_pages[entry.device_id] = page_interval;

        if (memory_map_.intersects_tenant_writable(
                {entry.itt_address, itt_end}, tenant)) {
            report.error(Code::IttInTenantWritableMemory,
                         "ITT for DeviceID " + std::to_string(entry.device_id) +
                             " points into tenant-writable memory",
                         index, entry.itt_address, tenant, entry.device_id);
        }
    }
    return report;
}

Report ItsGuard::audit_collection_table(
    const std::vector<CollectionTableEntry>& entries) const {
    Report report;
    std::map<CollectionId, CollectionTableEntry> seen;
    for (std::size_t row = 0; row < entries.size(); ++row) {
        const CollectionTableEntry& entry = entries[row];
        const std::uint32_t index = static_cast<std::uint32_t>(row);
        if (!entry.valid) {
            continue;
        }
        TenantId tenant = entry.tenant_id;
        const auto owner = collection_owners_.find(entry.collection_id);
        if (owner != collection_owners_.end()) {
            if (tenant != kInvalidTenant && tenant != owner->second.tenant) {
                report.error(Code::CollectionTenantConflict,
                             "CollectionID " +
                                 std::to_string(entry.collection_id) +
                                 " is bound to tenant " +
                                 std::to_string(owner->second.tenant) +
                                 " but entry claims tenant " +
                                 std::to_string(tenant),
                             index, entry.target_address, tenant);
            }
            if (entry.target_address != owner->second.target_address) {
                report.error(Code::CollectionTargetConflict,
                             "CollectionID " +
                                 std::to_string(entry.collection_id) +
                                 " target 0x" +
                                 std::to_string(entry.target_address) +
                                 " differs from approved Redistributor 0x" +
                                 std::to_string(owner->second.target_address),
                             index, entry.target_address, tenant);
            }
            tenant = owner->second.tenant;
        } else if (tenant == kInvalidTenant &&
                   options_.reject_unregistered_collections) {
            report.error(Code::CollectionNotAssigned,
                         "CollectionID " +
                             std::to_string(entry.collection_id) +
                             " has no tenant assignment",
                         index, entry.target_address);
        }
        const auto policy = tenants_.find(tenant);
        if (tenant != kInvalidTenant && policy == tenants_.end()) {
            report.error(Code::TenantPolicyMissing,
                         "Tenant " + std::to_string(tenant) +
                             " has no Redistributor/LPI policy",
                         index, entry.target_address, tenant);
        } else if (policy != tenants_.end() &&
                   !policy->second.redistributor_ids.empty()) {
            bool allowed = false;
            for (const std::uint32_t rd : policy->second.redistributor_ids) {
                if (static_cast<Address>(rd) == entry.target_address) {
                    allowed = true;
                    break;
                }
            }
            if (!allowed) {
                report.error(Code::RedistributorNotAllowed,
                             "CollectionID " +
                                 std::to_string(entry.collection_id) +
                                 " targets Redistributor " +
                                 std::to_string(entry.target_address) +
                                 " outside tenant " + std::to_string(tenant),
                             index, entry.target_address, tenant);
            }
        }
        if (entry.target_address > 0xffffULL) {
            report.error(Code::CollectionTargetConflict,
                         "CollectionID " +
                             std::to_string(entry.collection_id) +
                             " has an invalid Redistributor/PE identifier",
                         index, entry.target_address, tenant);
        }
        const auto previous = seen.find(entry.collection_id);
        if (previous != seen.end() &&
            (previous->second.tenant_id != entry.tenant_id ||
             previous->second.target_address != entry.target_address)) {
            report.error(Code::CollectionTableDuplicate,
                         "CollectionID " +
                             std::to_string(entry.collection_id) +
                             " has conflicting table rows",
                         index, entry.target_address, tenant);
        }
        seen[entry.collection_id] = entry;
    }
    return report;
}

Report ItsGuard::audit_vpe_table(const std::vector<VpeTableEntry>& entries) const {
    Report report;
    std::map<VpeId, TenantId> seen_tenants;
    std::vector<std::pair<VpeId, PhysicalInterval>> seen_vpt;
    for (std::size_t row = 0; row < entries.size(); ++row) {
        const VpeTableEntry& entry = entries[row];
        const std::uint32_t index = static_cast<std::uint32_t>(row);
        if (!entry.valid) {
            continue;
        }
        TenantId tenant = entry.tenant_id;
        const auto owner = vpe_owners_.find(entry.vpe_id);
        if (owner != vpe_owners_.end()) {
            if (tenant != kInvalidTenant && tenant != owner->second) {
                report.error(Code::VpeTenantConflict,
                             "vPEID " + std::to_string(entry.vpe_id) +
                                 " is bound to tenant " +
                                 std::to_string(owner->second) +
                                 " but table entry claims tenant " +
                                 std::to_string(tenant),
                             index, entry.vpt_address, tenant);
            }
            tenant = owner->second;
        } else if (tenant == kInvalidTenant) {
            report.error(Code::VpeNotAssigned,
                         "vPEID " + std::to_string(entry.vpe_id) +
                             " has no unique tenant binding",
                         index, entry.vpt_address);
        }
        if (tenant != kInvalidTenant && tenants_.find(tenant) == tenants_.end()) {
            report.error(Code::TenantPolicyMissing,
                         "Tenant " + std::to_string(tenant) + " has no policy",
                         index, entry.vpt_address, tenant);
        }
        const auto previous_tenant = seen_tenants.find(entry.vpe_id);
        if (previous_tenant != seen_tenants.end() &&
            previous_tenant->second != tenant) {
            report.error(Code::VpeTenantConflict,
                         "vPEID " + std::to_string(entry.vpe_id) +
                             " is simultaneously bound to tenants " +
                             std::to_string(previous_tenant->second) + " and " +
                             std::to_string(tenant),
                         index, entry.vpt_address, tenant);
        }
        seen_tenants[entry.vpe_id] = tenant;

        if (!is_aligned(entry.vpt_address, options_.vpt_alignment)) {
            report.error(Code::VptAlignment,
                         "VPT 0x" + std::to_string(entry.vpt_address) +
                             " for vPEID " + std::to_string(entry.vpe_id) +
                             " is not " +
                             std::to_string(options_.vpt_alignment) + " bytes aligned",
                         index, entry.vpt_address, tenant, 0, 0);
        }
        const std::uint64_t vpt_bytes = entry.vpt_size_bytes != 0
                                            ? entry.vpt_size_bytes
                                            : options_.vpt_alignment;
        Address vpt_end = entry.vpt_address;
        if (entry.vpt_address > kMaxPhysicalAddress ||
            !checked_interval_end(entry.vpt_address, vpt_bytes, vpt_end)) {
            report.error(Code::VptOverlap,
                         "VPT extent for vPEID " +
                             std::to_string(entry.vpe_id) + " overflows",
                         index, entry.vpt_address, tenant);
            continue;
        }
        const PhysicalInterval interval{entry.vpt_address, vpt_end};
        for (const auto& previous : seen_vpt) {
            if (intervals_overlap(previous.second, interval)) {
                report.error(Code::VptOverlap,
                             "VPT for vPEID " + std::to_string(entry.vpe_id) +
                                 " overlaps VPT physical region of vPEID " +
                                 std::to_string(previous.first),
                             index, entry.vpt_address, tenant);
            }
        }
        seen_vpt.emplace_back(entry.vpe_id, interval);

        const auto policy = tenants_.find(tenant);
        if (policy != tenants_.end() &&
            !policy->second.redistributor_ids.empty()) {
            bool allowed = false;
            for (const std::uint32_t rd : policy->second.redistributor_ids) {
                if (static_cast<Address>(rd) == entry.rd_target) {
                    allowed = true;
                    break;
                }
            }
            if (!allowed) {
                report.error(Code::RedistributorNotAllowed,
                             "vPEID " + std::to_string(entry.vpe_id) +
                                 " targets Redistributor " +
                                 std::to_string(entry.rd_target) +
                                 " outside tenant " + std::to_string(tenant),
                             index, entry.vpt_address, tenant);
            }
        }
    }
    return report;
}

Report ItsGuard::audit_device_table_image(const BaserInfo& baser,
                                          const std::uint8_t* data,
                                          std::size_t size) const {
    Report report = audit_baser(baser.index, baser.raw, TableType::Device);
    if (data == nullptr || size == 0) {
        report.error(Code::MalformedCommand, "Device Table image is empty",
                     baser.index, baser.address);
        return report;
    }
    if (baser.entry_size_bytes < 8U) {
        report.error(Code::BaserInvalidEntrySize,
                     "Device Table entry size must be at least 8 bytes",
                     baser.index, baser.address);
        return report;
    }

    std::vector<DeviceTableEntry> entries;
    const std::size_t stride = static_cast<std::size_t>(baser.entry_size_bytes);
    for (std::size_t offset = 0; offset + sizeof(std::uint64_t) <= size;
         offset += stride) {
        const std::uint64_t word = load_le64(data + offset);
        DeviceTableEntry entry = decode_device_entry(word);
        entry.device_id = static_cast<DeviceId>(offset / stride);
        entries.push_back(entry);
    }
    const Report table_report = audit_device_table(entries);
    for (const Finding& finding : table_report.findings()) {
        report.add(finding);
    }
    return report;
}

Report ItsGuard::audit_collection_table_image(const BaserInfo& baser,
                                                const std::uint8_t* data,
                                                std::size_t size) const {
    Report report = audit_baser(baser.index, baser.raw, TableType::Collection);
    if (data == nullptr || size == 0) {
        report.error(Code::MalformedCommand, "Collection Table image is empty",
                     baser.index, baser.address);
        return report;
    }
    if (baser.entry_size_bytes < 8U) {
        report.error(Code::BaserInvalidEntrySize,
                     "Collection Table entry size must be at least 8 bytes",
                     baser.index, baser.address);
        return report;
    }

    std::vector<CollectionTableEntry> entries;
    const std::size_t stride = static_cast<std::size_t>(baser.entry_size_bytes);
    for (std::size_t offset = 0; offset + sizeof(std::uint64_t) <= size;
         offset += stride) {
        const std::uint64_t word = load_le64(data + offset);
        CollectionTableEntry entry = decode_collection_entry(word);
        entry.collection_id = static_cast<CollectionId>(offset / stride);
        entries.push_back(entry);
    }
    const Report table_report = audit_collection_table(entries);
    for (const Finding& finding : table_report.findings()) {
        report.add(finding);
    }
    return report;
}

Report ItsGuard::audit_vpe_table_image(const BaserInfo& baser,
                                        const std::uint8_t* data,
                                        std::size_t size) const {
    Report report = audit_baser(baser.index, baser.raw, TableType::Vpe);
    if (data == nullptr || size == 0) {
        report.error(Code::MalformedCommand, "VPE Table image is empty",
                     baser.index, baser.address);
        return report;
    }
    if (baser.entry_size_bytes < 8U) {
        report.error(Code::BaserInvalidEntrySize,
                     "VPE Table entry size must be at least 8 bytes",
                     baser.index, baser.address);
        return report;
    }

    std::vector<VpeTableEntry> entries;
    const std::size_t stride = static_cast<std::size_t>(baser.entry_size_bytes);
    for (std::size_t offset = 0; offset + sizeof(std::uint64_t) <= size;
         offset += stride) {
        const std::uint64_t word = load_le64(data + offset);
        VpeTableEntry entry = decode_vpe_entry(word);
        entry.vpe_id = static_cast<VpeId>(offset / stride);
        entries.push_back(entry);
    }
    const Report table_report = audit_vpe_table(entries);
    for (const Finding& finding : table_report.findings()) {
        report.add(finding);
    }
    return report;
}

Report ItsGuard::audit_vpropbaser(std::uint64_t raw) const {
    Report report;
    if ((raw >> 63U) == 0) {
        report.error(Code::VpropBaserInvalid,
                     "GITS_VPROPBASER Valid bit is clear", 0, raw);
        return report;
    }
    const Address address = raw & bit_mask(51U, 12U);
    const std::uint32_t id_bits = static_cast<std::uint32_t>(raw & 0x1fU);
    if (address > kMaxPhysicalAddress || !is_aligned(address, kPageSize)) {
        report.error(Code::VpropBaserInvalid,
                     "GITS_VPROPBASER address is invalid or not page aligned",
                     0, address);
    }
    if (id_bits > 24U) {
        report.error(Code::VpropBaserInvalid,
                     "GITS_VPROPBASER IDBits encoding is unsupported", 0, address);
    }
    if (memory_map_.intersects_tenant_writable({address, address + kPageSize},
                                               kInvalidTenant)) {
        report.error(Code::VpropBaserInvalid,
                     "GITS_VPROPBASER property table intersects tenant-writable memory",
                     0, address);
    }
    return report;
}

Report ItsGuard::audit_pending_table(
    const PendingTableInfo& table,
    const std::vector<std::uint32_t>& intids) const {
    Report report;
    if (!is_aligned(table.address, table.alignment)) {
        report.error(Code::PendingTableAlignment,
                     "LPI Pending Table address is not aligned to " +
                         std::to_string(table.alignment) + " bytes",
                     0, table.address, table.tenant);
    }
    if (table.byte_size == 0) {
        report.error(Code::PendingTableOutOfBounds,
                     "LPI Pending Table size is zero", 0, table.address,
                     table.tenant);
        return report;
    }
    Address table_end = table.address;
    if (!checked_interval_end(table.address, table.byte_size, table_end) ||
        table.address > kMaxPhysicalAddress) {
        report.error(Code::PendingTableOutOfBounds,
                     "LPI Pending Table extent overflows physical address space",
                     0, table.address, table.tenant);
        return report;
    }
    for (std::size_t i = 0; i < intids.size(); ++i) {
        const std::uint32_t intid = intids[i];
        const std::uint32_t index = static_cast<std::uint32_t>(i);
        if (intid < options_.min_lpi_intid) {
            report.error(Code::LpiIdTooLow,
                         "Pending access for INTID " + std::to_string(intid) +
                             " is below the LPI range",
                         index, table.address, table.tenant, 0, 0, intid);
            continue;
        }
        if (intid < table.first_intid) {
            report.error(Code::PendingTableOutOfBounds,
                         "INTID " + std::to_string(intid) +
                             " precedes Pending Table base INTID " +
                             std::to_string(table.first_intid),
                         index, table.address, table.tenant, 0, 0, intid);
            continue;
        }
        const std::uint64_t bit_index =
            static_cast<std::uint64_t>(intid) - table.first_intid;
        const std::uint64_t required_bytes = bit_index / 8U + 1U;
        if (required_bytes > table.byte_size) {
            report.error(Code::PendingTableOutOfBounds,
                         "INTID " + std::to_string(intid) +
                             " pending bit requires byte offset " +
                             std::to_string(required_bytes - 1U) +
                             " outside " + std::to_string(table.byte_size) +
                             "-byte Pending Table",
                         index, table.address, table.tenant, 0, 0, intid);
        }
    }
    return report;
}

namespace {

struct DeviceBinding {
    TenantId tenant = kInvalidTenant;
    std::uint32_t size = 0;
    Address itt_address = 0;
    std::uint32_t index = kNoCommandIndex;
    bool valid = false;
};

struct CollectionBinding {
    TenantId tenant = kInvalidTenant;
    Address target_address = 0;
    std::uint32_t index = kNoCommandIndex;
    bool valid = false;
};

struct PintidBinding {
    TenantId tenant = kInvalidTenant;
    DeviceId device_id = 0;
    EventId event_id = 0;
    CollectionId collection_id = 0;
    std::uint32_t index = kNoCommandIndex;
};

struct EventBinding {
    TenantId tenant = kInvalidTenant;
    DeviceId device_id = 0;
    EventId event_id = 0;
    std::uint32_t pintid = 0;
    CollectionId collection_id = 0;
    std::uint32_t index = kNoCommandIndex;
};

struct VpeBinding {
    TenantId tenant = kInvalidTenant;
    Address vpt_address = 0;
    std::uint32_t index = kNoCommandIndex;
    bool valid = false;
};

struct CommandState {
    std::map<DeviceId, DeviceBinding> devices;
    std::map<CollectionId, CollectionBinding> collections;
    std::map<std::uint32_t, PintidBinding> pintids;
    std::map<std::pair<DeviceId, EventId>, EventBinding> events;
    std::map<VpeId, VpeBinding> vpes;
    std::map<DeviceId, PhysicalInterval> itt_intervals;
    std::map<VpeId, PhysicalInterval> vpt_intervals;
    std::uint32_t pending_mutations = 0;
    std::uint32_t first_mutation = kNoCommandIndex;
    std::uint32_t last_mutation = kNoCommandIndex;
};

void mark_mutation(CommandState& state, std::uint32_t index) {
    ++state.pending_mutations;
    if (state.first_mutation == kNoCommandIndex) {
        state.first_mutation = index;
    }
    state.last_mutation = index;
}

void check_lpi_identifier(Report& report, const GuardOptions& options,
                           const std::map<TenantId, TenantPolicy>& tenants,
                           TenantId tenant, std::uint32_t intid,
                           std::uint32_t index, const ItsCommand& command) {
    if (intid < options.min_lpi_intid) {
        report.error(Code::LpiIdTooLow,
                     "pINTID/vINTID " + std::to_string(intid) +
                         " is below the legal LPI minimum " +
                         std::to_string(options.min_lpi_intid),
                     index, 0, tenant, command.device_id, command.event_id, intid);
    }
    if (intid > options.max_lpi_intid) {
        report.error(Code::LpiIdTooHigh,
                     "pINTID/vINTID " + std::to_string(intid) +
                         " exceeds the supported LPI maximum",
                     index, 0, tenant, command.device_id, command.event_id, intid);
    }
    const auto policy = tenants.find(tenant);
    if (policy == tenants.end()) {
        report.error(Code::TenantPolicyMissing,
                     "Tenant " + std::to_string(tenant) +
                         " has no approved LPI quota",
                     index, 0, tenant, command.device_id, command.event_id, intid);
        return;
    }
    bool allowed = false;
    for (const LpiQuota& quota : policy->second.lpi_quotas) {
        if (intid >= quota.begin && intid <= quota.end) {
            allowed = true;
            break;
        }
    }
    if (!allowed) {
        report.error(Code::LpiOutsideQuota,
                     "LPI " + std::to_string(intid) +
                         " is outside tenant " + std::to_string(tenant) +
                         "'s approved quota interval",
                     index, 0, tenant, command.device_id, command.event_id, intid);
    }
}

TenantId resolve_device_tenant(
    const ItsCommand& command, std::uint32_t index, const GuardOptions& options,
    const std::map<DeviceId, TenantId>& owners, Report& report) {
    TenantId tenant = command.tenant_id;
    const auto owner = owners.find(command.device_id);
    if (owner != owners.end()) {
        if (tenant != kInvalidTenant && tenant != owner->second) {
            report.error(Code::DeviceTenantConflict,
                         "DeviceID " + std::to_string(command.device_id) +
                             " is owned by tenant " +
                             std::to_string(owner->second) +
                             " but command targets tenant " +
                             std::to_string(tenant),
                         index, command.itt_address, tenant, command.device_id,
                         command.event_id, command.pintid);
        }
        tenant = owner->second;
    } else if (tenant == kInvalidTenant &&
               options.reject_unregistered_devices) {
        report.error(Code::DeviceNotAssigned,
                     "MAP command uses unregistered DeviceID " +
                         std::to_string(command.device_id),
                     index, command.itt_address, kInvalidTenant,
                     command.device_id, command.event_id, command.pintid);
    }
    return tenant;
}

TenantId resolve_collection_tenant(
    const ItsCommand& command, std::uint32_t index, const GuardOptions& options,
    const std::map<CollectionId, CollectionAssignment>& owners,
    const CommandState& state, Report& report) {
    TenantId tenant = command.tenant_id;
    const auto owner = owners.find(command.collection_id);
    if (owner != owners.end()) {
        if (tenant != kInvalidTenant && tenant != owner->second.tenant) {
            report.error(Code::CollectionTenantConflict,
                         "CollectionID " +
                             std::to_string(command.collection_id) +
                             " is owned by tenant " +
                             std::to_string(owner->second.tenant) +
                             " but command targets tenant " +
                             std::to_string(tenant),
                         index, command.target_address, tenant);
        }
        tenant = owner->second.tenant;
    } else {
        const auto observed = state.collections.find(command.collection_id);
        if (observed != state.collections.end() && observed->second.valid) {
            if (tenant != kInvalidTenant && tenant != observed->second.tenant) {
                report.error(Code::CollectionTenantConflict,
                             "CollectionID " +
                                 std::to_string(command.collection_id) +
                                 " was mapped by tenant " +
                                 std::to_string(observed->second.tenant),
                             index, command.target_address, tenant);
            }
            tenant = observed->second.tenant;
        } else if (tenant == kInvalidTenant &&
                   options.reject_unregistered_collections) {
            report.error(Code::CollectionNotAssigned,
                         "Mapping command uses unregistered CollectionID " +
                             std::to_string(command.collection_id),
                         index, command.target_address);
        }
    }
    return tenant;
}

void check_itt_command(const ItsCommand& command, std::uint32_t index,
                       const GuardOptions& options, const MemoryMap& memory,
                       TenantId tenant, CommandState& state, Report& report) {
    if (command.size > 31U ||
        static_cast<std::uint64_t>(command.size) + 1U >
            static_cast<std::uint64_t>(options.max_event_bits)) {
        report.error(Code::DeviceSizeTooLarge,
                     "MAPD DeviceID " + std::to_string(command.device_id) +
                         " Size=" + std::to_string(command.size) +
                         " exceeds the configured EventID width",
                     index, command.itt_address, tenant, command.device_id);
        return;
    }
    if (!is_aligned(command.itt_address, kDteIttAlignment)) {
        report.error(Code::IttAlignment,
                     "MAPD ITT_addr 0x" + std::to_string(command.itt_address) +
                         " is not 256-byte aligned",
                     index, command.itt_address, tenant, command.device_id);
    }
    const std::uint64_t event_count = event_id_count(command.size);
    const std::uint64_t entry_bytes = options.itt_entry_bytes == 0
                                          ? kArchitectedIteSize
                                          : options.itt_entry_bytes;
    std::uint64_t itt_bytes = 0;
    if (event_count == 0 || event_count >
                                 std::numeric_limits<std::uint64_t>::max() /
                                     entry_bytes) {
        report.error(Code::IttAddressOutOfRange,
                     "MAPD ITT extent overflows for DeviceID " +
                         std::to_string(command.device_id),
                     index, command.itt_address, tenant, command.device_id);
        return;
    }
    itt_bytes = event_count * entry_bytes;
    Address itt_end = command.itt_address;
    if (command.itt_address > kMaxPhysicalAddress ||
        !checked_interval_end(command.itt_address, itt_bytes, itt_end)) {
        report.error(Code::IttAddressOutOfRange,
                     "MAPD ITT for DeviceID " +
                         std::to_string(command.device_id) +
                         " escapes the physical address range",
                     index, command.itt_address, tenant, command.device_id);
        return;
    }
    const PhysicalInterval page_interval =
        page_aligned_interval(command.itt_address, itt_bytes, kPageSize);
    for (const auto& previous : state.itt_intervals) {
        if (previous.first == command.device_id) {
            continue;
        }
        if (intervals_overlap(previous.second, page_interval)) {
            report.error(Code::IttOverlap,
                         "MAPD ITT for DeviceID " +
                             std::to_string(command.device_id) +
                             " overlaps ITT pages of DeviceID " +
                             std::to_string(previous.first),
                         index, command.itt_address, tenant, command.device_id);
        }
    }
    state.itt_intervals[command.device_id] = page_interval;
    if (memory.intersects_tenant_writable({command.itt_address, itt_end},
                                          tenant)) {
        report.error(Code::IttInTenantWritableMemory,
                     "MAPD ITT_addr for DeviceID " +
                         std::to_string(command.device_id) +
                         " is in tenant-writable memory",
                     index, command.itt_address, tenant, command.device_id);
    }
}

std::uint32_t effective_event_size(const ItsCommand& command,
                                  const CommandState& state) {
    const auto device = state.devices.find(command.device_id);
    if (device != state.devices.end() && device->second.valid) {
        return device->second.size;
    }
    return command.size;
}

void check_event_range(const ItsCommand& command, std::uint32_t index,
                       std::uint32_t size, TenantId tenant, Report& report) {
    if (size > 31U || !event_id_in_range(command.event_id, size)) {
        report.error(Code::EventIdOutOfRange,
                     "EventID " + std::to_string(command.event_id) +
                         " is outside " +
                         std::to_string(event_id_count(size)) +
                         " entries for Size=" + std::to_string(size),
                     index, 0, tenant, command.device_id, command.event_id,
                     command.pintid);
    }
}

void audit_physical_mapping(const ItsCommand& command, std::uint32_t index,
                            const GuardOptions& options,
                            const std::map<TenantId, TenantPolicy>& tenants,
                            TenantId device_tenant, TenantId collection_tenant,
                            CommandState& state, Report& report) {
    TenantId tenant = device_tenant != kInvalidTenant ? device_tenant
                                                     : collection_tenant;
    if (device_tenant != kInvalidTenant && collection_tenant != kInvalidTenant &&
        device_tenant != collection_tenant) {
        report.error(Code::CollectionTenantConflict,
                     "DeviceID " + std::to_string(command.device_id) +
                         " belongs to tenant " +
                         std::to_string(device_tenant) +
                         " but CollectionID " +
                         std::to_string(command.collection_id) +
                         " belongs to tenant " +
                         std::to_string(collection_tenant),
                     index, command.target_address, tenant, command.device_id,
                     command.event_id, command.pintid);
    }
    const std::uint32_t size = effective_event_size(command, state);
    if (state.devices.find(command.device_id) == state.devices.end() &&
        command.size == 0U) {
        report.error(Code::DeviceTableMissing,
                     "MAPTI/MAPI for DeviceID " +
                         std::to_string(command.device_id) +
                         " precedes a valid MAPD or lacks Size",
                     index, command.itt_address, tenant, command.device_id,
                     command.event_id, command.pintid);
    }
    check_event_range(command, index, size, tenant, report);
    check_lpi_identifier(report, options, tenants, tenant, command.pintid,
                        index, command);

    const auto existing = state.pintids.find(command.pintid);
    if (existing != state.pintids.end()) {
        const PintidBinding& old = existing->second;
        if (old.tenant != tenant || old.device_id != command.device_id ||
            old.event_id != command.event_id ||
            old.collection_id != command.collection_id) {
            report.error(Code::PintidOwnerConflict,
                         "pINTID " + std::to_string(command.pintid) +
                             " is already bound to DeviceID " +
                             std::to_string(old.device_id) +
                             ", EventID " + std::to_string(old.event_id) +
                             ", CollectionID " +
                             std::to_string(old.collection_id) +
                             " in tenant " + std::to_string(old.tenant) +
                             "; new binding is DeviceID " +
                             std::to_string(command.device_id) +
                             ", EventID " + std::to_string(command.event_id) +
                             ", CollectionID " +
                             std::to_string(command.collection_id) +
                             " in tenant " + std::to_string(tenant),
                         index, 0, tenant, command.device_id, command.event_id,
                         command.pintid);
        }
    }
    state.pintids[command.pintid] =
        PintidBinding{tenant, command.device_id, command.event_id,
                      command.collection_id, index};
    state.events[{command.device_id, command.event_id}] =
        EventBinding{tenant, command.device_id, command.event_id,
                     command.pintid, command.collection_id, index};
    mark_mutation(state, index);
}

void process_command(const ItsCommand& command, std::uint32_t index,
                     const GuardOptions& options, const MemoryMap& memory,
                     const std::map<TenantId, TenantPolicy>& tenants,
                     const std::map<DeviceId, TenantId>& device_owners,
                     const std::map<CollectionId, CollectionAssignment>& collection_owners,
                     const std::map<VpeId, TenantId>& vpe_owners,
                     Report& report, CommandState& state) {
    if (command.kind == CommandKind::Unknown ||
        command.kind == CommandKind::None) {
        report.error(Code::UnsupportedCommand,
                     "Command at queue index " + std::to_string(index) +
                         " has an unknown or missing ITS opcode",
                     index);
        return;
    }

    switch (command.kind) {
    case CommandKind::MapD: {
        const TenantId tenant =
            resolve_device_tenant(command, index, options, device_owners, report);
        if (command.valid) {
            check_itt_command(command, index, options, memory, tenant, state, report);
        }
        state.devices[command.device_id] =
            DeviceBinding{tenant, command.size, command.itt_address, index,
                          command.valid};
        mark_mutation(state, index);
        break;
    }
    case CommandKind::MapC: {
        const TenantId tenant = resolve_collection_tenant(
            command, index, options, collection_owners, state, report);
        const auto owner = collection_owners.find(command.collection_id);
        if (owner != collection_owners.end() &&
            command.target_address != owner->second.target_address) {
            report.error(Code::CollectionTargetConflict,
                         "MAPC CollectionID " +
                             std::to_string(command.collection_id) +
                             " target 0x" + std::to_string(command.target_address) +
                             " differs from approved target 0x" +
                             std::to_string(owner->second.target_address),
                         index, command.target_address, tenant);
        }
        const auto policy = tenants.find(tenant);
        if (tenant != kInvalidTenant && policy != tenants.end() &&
            !policy->second.redistributor_ids.empty()) {
            bool allowed = false;
            for (const std::uint32_t rd : policy->second.redistributor_ids) {
                if (static_cast<Address>(rd) == command.target_address) {
                    allowed = true;
                    break;
                }
            }
            if (!allowed) {
                report.error(Code::RedistributorNotAllowed,
                             "MAPC target Redistributor " +
                                 std::to_string(command.target_address) +
                                 " is not approved for tenant " +
                                 std::to_string(tenant),
                             index, command.target_address, tenant);
            }
        }
        state.collections[command.collection_id] =
            CollectionBinding{tenant, command.target_address, index, command.valid};
        mark_mutation(state, index);
        break;
    }
    case CommandKind::MapTi:
    case CommandKind::MapApi: {
        const TenantId device_tenant =
            resolve_device_tenant(command, index, options, device_owners, report);
        const TenantId collection_tenant = resolve_collection_tenant(
            command, index, options, collection_owners, state, report);
        audit_physical_mapping(command, index, options, tenants, device_tenant,
                               collection_tenant, state, report);
        break;
    }
    case CommandKind::MovI: {
        const auto event_key = std::make_pair(command.device_id, command.event_id);
        const auto old_event = state.events.find(event_key);
        if (old_event == state.events.end()) {
            report.error(Code::MappingNotFound,
                         "MOVI references unmapped DeviceID " +
                             std::to_string(command.device_id) + " EventID " +
                             std::to_string(command.event_id),
                         index, 0, command.tenant_id, command.device_id,
                         command.event_id);
            break;
        }
        const TenantId collection_tenant = resolve_collection_tenant(
            command, index, options, collection_owners, state, report);
        if (collection_tenant != kInvalidTenant &&
            collection_tenant != old_event->second.tenant) {
            report.error(Code::CollectionTenantConflict,
                         "MOVI moves DeviceID " +
                             std::to_string(command.device_id) + " EventID " +
                             std::to_string(command.event_id) +
                             " from tenant " +
                             std::to_string(old_event->second.tenant) +
                             " to CollectionID " +
                             std::to_string(command.collection_id) +
                             " in tenant " + std::to_string(collection_tenant),
                         index, command.target_address, collection_tenant,
                         command.device_id, command.event_id,
                         old_event->second.pintid);
        }
        old_event->second.collection_id = command.collection_id;
        old_event->second.index = index;
        const auto pintid = state.pintids.find(old_event->second.pintid);
        if (pintid != state.pintids.end()) {
            pintid->second.collection_id = command.collection_id;
            pintid->second.index = index;
        }
        mark_mutation(state, index);
        break;
    }
    case CommandKind::Discard: {
        const std::uint32_t size = effective_event_size(command, state);
        check_event_range(command, index, size, command.tenant_id, report);
        const auto event_key = std::make_pair(command.device_id, command.event_id);
        const auto old_event = state.events.find(event_key);
        if (old_event != state.events.end()) {
            state.pintids.erase(old_event->second.pintid);
            state.events.erase(old_event);
        }
        mark_mutation(state, index);
        break;
    }
    case CommandKind::Inv:
    case CommandKind::VInv: {
        const std::uint32_t size = effective_event_size(command, state);
        if (state.devices.find(command.device_id) != state.devices.end() ||
            command.size != 0U) {
            check_event_range(command, index, size, command.tenant_id, report);
        }
        break;
    }
    case CommandKind::InvAll:
    case CommandKind::VInvAll:
    case CommandKind::Int:
    case CommandKind::Clear:
    case CommandKind::MovAll:
        break;
    case CommandKind::Sync:
    case CommandKind::VSync:
        state.pending_mutations = 0;
        state.first_mutation = kNoCommandIndex;
        state.last_mutation = kNoCommandIndex;
        break;
    case CommandKind::VMApp: {
        TenantId tenant = command.tenant_id;
        const auto owner = vpe_owners.find(command.vpe_id);
        if (owner != vpe_owners.end()) {
            if (tenant != kInvalidTenant && tenant != owner->second) {
                report.error(Code::VpeTenantConflict,
                             "VMAPP vPEID " + std::to_string(command.vpe_id) +
                                 " is owned by tenant " +
                                 std::to_string(owner->second) +
                                 " but command targets tenant " +
                                 std::to_string(tenant),
                             index, command.vpt_address, tenant);
            }
            tenant = owner->second;
        } else if (tenant == kInvalidTenant &&
                   options.reject_unregistered_devices) {
            report.error(Code::VpeNotAssigned,
                         "VMAPP uses unregistered vPEID " +
                             std::to_string(command.vpe_id),
                         index, command.vpt_address);
        }
        if (tenant != kInvalidTenant && tenants.find(tenant) == tenants.end()) {
            report.error(Code::TenantPolicyMissing,
                         "Tenant " + std::to_string(tenant) + " has no GICv4 policy",
                         index, command.vpt_address, tenant);
        }
        const auto previous_vpe = state.vpes.find(command.vpe_id);
        if (previous_vpe != state.vpes.end() && previous_vpe->second.valid &&
            previous_vpe->second.tenant != tenant) {
            report.error(Code::VpeTenantConflict,
                         "vPEID " + std::to_string(command.vpe_id) +
                             " is remapped across tenants without a teardown barrier",
                         index, command.vpt_address, tenant);
        }
        if (command.valid) {
            if (!is_aligned(command.vpt_address, options.vpt_alignment)) {
                report.error(Code::VptAlignment,
                             "VMAPP VPT 0x" +
                                 std::to_string(command.vpt_address) +
                                 " is not " +
                                 std::to_string(options.vpt_alignment) +
                                 " bytes aligned",
                             index, command.vpt_address, tenant);
            }
            const std::uint64_t vpt_bytes = command.vpt_size_bytes != 0
                                                ? command.vpt_size_bytes
                                                : options.vpt_alignment;
            Address vpt_end = command.vpt_address;
            if (command.vpt_address > kMaxPhysicalAddress ||
                !checked_interval_end(command.vpt_address, vpt_bytes, vpt_end)) {
                report.error(Code::VptOverlap,
                             "VMAPP VPT extent overflows for vPEID " +
                                 std::to_string(command.vpe_id),
                             index, command.vpt_address, tenant);
            } else {
                const PhysicalInterval interval{command.vpt_address, vpt_end};
                for (const auto& previous : state.vpt_intervals) {
                    if (previous.first == command.vpe_id) {
                        continue;
                    }
                    if (intervals_overlap(previous.second, interval)) {
                        report.error(Code::VptOverlap,
                                     "VMAPP VPT for vPEID " +
                                         std::to_string(command.vpe_id) +
                                         " overlaps VPT of vPEID " +
                                         std::to_string(previous.first),
                                     index, command.vpt_address, tenant);
                    }
                }
                state.vpt_intervals[command.vpe_id] = interval;
            }
            const auto policy = tenants.find(tenant);
            if (policy != tenants.end() &&
                !policy->second.redistributor_ids.empty()) {
                bool allowed = false;
                for (const std::uint32_t rd : policy->second.redistributor_ids) {
                    if (static_cast<Address>(rd) == command.target_address) {
                        allowed = true;
                        break;
                    }
                }
                if (!allowed) {
                    report.error(Code::RedistributorNotAllowed,
                                 "VMAPP vPEID " + std::to_string(command.vpe_id) +
                                     " targets Redistributor " +
                                     std::to_string(command.target_address) +
                                     " outside tenant " + std::to_string(tenant),
                                 index, command.vpt_address, tenant);
                }
            }
        }
        state.vpes[command.vpe_id] =
            VpeBinding{tenant, command.vpt_address, index, command.valid};
        mark_mutation(state, index);
        break;
    }
    case CommandKind::VMapTi:
    case CommandKind::VMapApi: {
        const TenantId device_tenant =
            resolve_device_tenant(command, index, options, device_owners, report);
        TenantId vpe_tenant = command.tenant_id;
        const auto vpe_owner = vpe_owners.find(command.vpe_id);
        if (vpe_owner != vpe_owners.end()) {
            if (vpe_tenant != kInvalidTenant &&
                vpe_tenant != vpe_owner->second) {
                report.error(Code::VpeTenantConflict,
                             "VMAPTI vPEID " + std::to_string(command.vpe_id) +
                                 " belongs to tenant " +
                                 std::to_string(vpe_owner->second),
                             index, command.vpt_address, vpe_tenant);
            }
            vpe_tenant = vpe_owner->second;
        } else {
            const auto observed = state.vpes.find(command.vpe_id);
            if (observed != state.vpes.end() && observed->second.valid) {
                vpe_tenant = observed->second.tenant;
            } else if (options.reject_unregistered_devices) {
                report.error(Code::VpeNotAssigned,
                             "VMAPTI uses unregistered vPEID " +
                                 std::to_string(command.vpe_id),
                             index, command.vpt_address);
            }
        }
        if (device_tenant != kInvalidTenant && vpe_tenant != kInvalidTenant &&
            device_tenant != vpe_tenant) {
            report.error(Code::VpeTenantConflict,
                         "VMAPTI DeviceID " + std::to_string(command.device_id) +
                             " tenant " + std::to_string(device_tenant) +
                             " does not match vPEID " +
                             std::to_string(command.vpe_id) + " tenant " +
                             std::to_string(vpe_tenant),
                         index, command.vpt_address, vpe_tenant,
                         command.device_id, command.event_id,
                         command.virtual_intid);
        }
        const TenantId tenant = device_tenant != kInvalidTenant
                                    ? device_tenant
                                    : vpe_tenant;
        const std::uint32_t size = effective_event_size(command, state);
        check_event_range(command, index, size, tenant, report);
        check_lpi_identifier(report, options, tenants, tenant,
                             command.virtual_intid != 0 ? command.virtual_intid
                                                        : command.pintid,
                             index, command);
        mark_mutation(state, index);
        break;
    }
    case CommandKind::VMovI:
        mark_mutation(state, index);
        break;
    case CommandKind::None:
    case CommandKind::Unknown:
        break;
    }
}

} // namespace

Report ItsGuard::audit_commands(const std::vector<ItsCommand>& commands) const {
    Report report;
    CommandState state;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        process_command(commands[i], static_cast<std::uint32_t>(i), options_,
                        memory_map_, tenants_, device_owners_,
                        collection_owners_, vpe_owners_, report, state);
    }
    if (options_.require_sync_barrier && state.pending_mutations != 0) {
        const Code code = Code::MissingSyncBarrier;
        const std::string message =
            "Mapping mutation ending at command index " +
            std::to_string(state.last_mutation) +
            " has no subsequent SYNC/VSYNC barrier; concurrent routing may "
            "reach a torn or destroyed tenant mapping";
        if (options_.barrier_violation_is_error) {
            report.error(code, message, state.last_mutation);
        } else {
            report.warning(code, message, state.last_mutation);
        }
    }
    return report;
}

Report ItsGuard::audit_command_queue(const std::uint8_t* data, std::size_t bytes,
                                     std::size_t entry_size) const {
    Report report;
    if (data == nullptr || bytes == 0) {
        return report;
    }
    if (entry_size != kCommandBlockSize) {
        report.error(Code::MalformedCommand,
                     "ITS command queue entries must be 32 bytes in this library",
                     0);
        return report;
    }
    if (bytes % kCommandBlockSize != 0) {
        report.error(Code::MalformedCommand,
                     "ITS command queue byte length is not a multiple of 32",
                     static_cast<std::uint32_t>(bytes / kCommandBlockSize));
    }
    std::vector<ItsCommand> commands;
    const std::size_t count = bytes / kCommandBlockSize;
    commands.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        Report decode_report;
        const std::uint8_t* block = data + i * kCommandBlockSize;
        ItsCommand command =
            decode_command_bytes(block, kCommandBlockSize, &decode_report);
        for (const Finding& finding : decode_report.findings()) {
            report.add(finding);
        }
        commands.push_back(command);
    }
    Report audit_report = audit_commands(commands);
    for (const Finding& finding : audit_report.findings()) {
        report.add(finding);
    }
    return report;
}

} // namespace its_guard
