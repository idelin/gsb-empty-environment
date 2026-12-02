#include "its_guard/its_guard.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                        \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition    \
                      << '\n';                                                                   \
        }                                                                                        \
    } while (0)

#define EXPECT_OK(report)                                                                        \
    do {                                                                                         \
        const its_guard::Report& expected_report = (report);                                     \
        ++g_checks;                                                                              \
        if (!expected_report.accepted() || expected_report.has_warnings()) {                      \
            ++g_failures;                                                                        \
            std::cerr << "Expected clean report at " << __FILE__ << ':' << __LINE__              \
                      << ":\n"                                                                   \
                      << expected_report.to_string();                                           \
        }                                                                                        \
    } while (0)

#define EXPECT_CODE(report, code)                                                                \
    do {                                                                                         \
        const its_guard::Report& code_report = (report);                                         \
        ++g_checks;                                                                              \
        if (!code_report.has_code(code)) {                                                       \
            ++g_failures;                                                                        \
            std::cerr << "Expected code " << its_guard::code_name(code) << " at " << __FILE__    \
                      << ':' << __LINE__ << ":\n"                                                \
                      << code_report.to_string();                                                \
        }                                                                                        \
    } while (0)

using namespace its_guard;

MemoryMap make_memory_map() {
    MemoryMap memory;
    memory.add(MemoryRange{0x80000000ULL, 0x04000000ULL, kInvalidTenant,
                           MemoryKind::HypervisorTable, "its-host-tables"});
    memory.add(MemoryRange{0x90000000ULL, 0x00100000ULL, 1U,
                           MemoryKind::TenantWritable, "tenant-1-ram"});
    memory.add(MemoryRange{0x91000000ULL, 0x00100000ULL, 2U,
                           MemoryKind::TenantWritable, "tenant-2-ram"});
    return memory;
}

TenantPolicy make_tenant(TenantId id, std::uint32_t lpi_begin,
                         std::uint32_t lpi_end, std::uint32_t rd) {
    TenantPolicy policy;
    policy.id = id;
    policy.lpi_quotas.push_back(LpiQuota{lpi_begin, lpi_end});
    policy.redistributor_ids.push_back(rd);
    return policy;
}

ItsCommand make_mapd(DeviceId device, std::uint32_t size, Address itt,
                     bool valid = true, TenantId tenant = kInvalidTenant) {
    ItsCommand command;
    command.kind = CommandKind::MapD;
    command.tenant_id = tenant;
    command.device_id = device;
    command.size = size;
    command.itt_address = itt;
    command.valid = valid;
    return command;
}

ItsCommand make_mapc(CollectionId collection, Address target,
                     bool valid = true, TenantId tenant = kInvalidTenant) {
    ItsCommand command;
    command.kind = CommandKind::MapC;
    command.tenant_id = tenant;
    command.collection_id = collection;
    command.target_address = target;
    command.valid = valid;
    return command;
}

ItsCommand make_mapti(DeviceId device, EventId event, std::uint32_t pintid,
                      CollectionId collection) {
    ItsCommand command;
    command.kind = CommandKind::MapTi;
    command.device_id = device;
    command.event_id = event;
    command.pintid = pintid;
    command.collection_id = collection;
    return command;
}

ItsCommand make_sync() {
    ItsCommand command;
    command.kind = CommandKind::Sync;
    return command;
}

ItsCommand make_vsync() {
    ItsCommand command;
    command.kind = CommandKind::VSync;
    return command;
}

ItsCommand make_vmapp(VpeId vpe, Address vpt, Address target,
                      std::uint64_t vpt_bytes = kVptAlignment) {
    ItsCommand command;
    command.kind = CommandKind::VMApp;
    command.vpe_id = vpe;
    command.valid = true;
    command.target_address = target;
    command.vpt_address = vpt;
    command.vpt_size_bytes = vpt_bytes;
    command.doorbell_intid = kMinLpiIntId + 1U;
    return command;
}

ItsCommand make_vmapti(DeviceId device, EventId event, VpeId vpe,
                       std::uint32_t virtual_intid) {
    ItsCommand command;
    command.kind = CommandKind::VMapTi;
    command.device_id = device;
    command.event_id = event;
    command.vpe_id = vpe;
    command.virtual_intid = virtual_intid;
    command.pintid = virtual_intid;
    command.doorbell_intid = kMinLpiIntId + 1U;
    return command;
}

void append_le64(std::vector<std::uint8_t>& queue, std::uint64_t value) {
    for (unsigned byte = 0; byte < 8U; ++byte) {
        queue.push_back(static_cast<std::uint8_t>(
            (value >> (byte * 8U)) & 0xffULL));
    }
}

void write_le64(std::vector<std::uint8_t>& buffer, std::size_t offset,
                std::uint64_t value) {
    for (unsigned byte = 0; byte < 8U; ++byte) {
        buffer[offset + static_cast<std::size_t>(byte)] =
            static_cast<std::uint8_t>((value >> (byte * 8U)) & 0xffULL);
    }
}

std::vector<std::uint8_t> encode_queue(const std::vector<ItsCommand>& commands) {
    std::vector<std::uint8_t> queue;
    queue.reserve(commands.size() * kCommandBlockSize);
    for (const ItsCommand& command : commands) {
        const std::array<std::uint64_t, 4> words = encode_command_block(command);
        for (std::uint64_t word : words) {
            append_le64(queue, word);
        }
    }
    return queue;
}

void test_compliant_mapd_mapc_mapti_sync() {
    ItsGuard guard;
    guard.set_memory_map(make_memory_map());
    guard.add_tenant(make_tenant(1U, 8192U, 8255U, 0U));
    guard.add_tenant(make_tenant(2U, 8256U, 8319U, 1U));
    CHECK(guard.assign_device(1U, 0x1000U));
    CHECK(guard.assign_collection(1U, 0x10U, 0U));
    CHECK(guard.assign_vpe(1U, 0x100U));

    const std::vector<ItsCommand> commands = {
        make_mapd(0x1000U, 3U, 0x80010000ULL),
        make_mapc(0x10U, 0U),
        make_mapti(0x1000U, 7U, 8192U, 0x10U),
        make_sync(),
    };

    const Report command_report = guard.audit_commands(commands);
    EXPECT_OK(command_report);

    DeviceTableEntry device_entry;
    device_entry.device_id = 0x1000U;
    device_entry.valid = true;
    device_entry.size = 3U;
    device_entry.itt_address = 0x80010000ULL;
    EXPECT_OK(guard.audit_device_table(std::vector<DeviceTableEntry>{device_entry}));

    CollectionTableEntry collection_entry;
    collection_entry.collection_id = 0x10U;
    collection_entry.valid = true;
    collection_entry.target_address = 0U;
    EXPECT_OK(
        guard.audit_collection_table(std::vector<CollectionTableEntry>{collection_entry}));

    std::uint64_t baser_raw = (1ULL << 63U) | (1ULL << 56U) |
                              (7ULL << 48U) | (0ULL << 8U) | 0x80000000ULL;
    const BaserInfo baser = decode_baser(0U, baser_raw);
    CHECK(baser.valid);
    CHECK(baser.type == TableType::Device);
    CHECK(baser.entry_size_bytes == 8U);
    CHECK(baser.page_size == kPageSize);
    CHECK(baser.address == 0x80000000ULL);
    EXPECT_OK(guard.audit_baser(0U, baser_raw, TableType::Device));

    const std::array<std::uint64_t, 4> mapti_words =
        encode_command_block(commands[2]);
    const ItsCommand decoded_mapti = decode_command_block(mapti_words);
    CHECK(decoded_mapti.kind == CommandKind::MapTi);
    CHECK(decoded_mapti.device_id == 0x1000U);
    CHECK(decoded_mapti.event_id == 7U);
    CHECK(decoded_mapti.pintid == 8192U);
    CHECK(decoded_mapti.collection_id == 0x10U);

    const std::array<std::uint64_t, 4> mapd_words =
        encode_command_block(commands[0]);
    const ItsCommand decoded_mapd = decode_command_block(mapd_words);
    CHECK(decoded_mapd.kind == CommandKind::MapD);
    CHECK(decoded_mapd.size == 3U);
    CHECK(decoded_mapd.itt_address == 0x80010000ULL);
    CHECK(decoded_mapd.valid);

    const std::uint64_t dte_word =
        1ULL | (3ULL << 1U) | ((0x80010000ULL >> 8U) << 6U);
    const DeviceTableEntry decoded_dte = decode_device_entry(dte_word);
    CHECK(decoded_dte.valid);
    CHECK(decoded_dte.size == 3U);
    CHECK(decoded_dte.itt_address == 0x80010000ULL);

    const CollectionTableEntry decoded_cte =
        decode_collection_entry(1ULL | (7ULL << 1U));
    CHECK(decoded_cte.valid);
    CHECK(decoded_cte.target_address == 7U);

    constexpr DeviceId image_device = 0x1000U;
    std::vector<std::uint8_t> device_image(
        (static_cast<std::size_t>(image_device) + 1U) * sizeof(std::uint64_t),
        0);
    const std::uint64_t image_dte =
        1ULL | (3ULL << 1U) | ((0x80010000ULL >> 8U) << 6U);
    write_le64(device_image, static_cast<std::size_t>(image_device) * 8U,
               image_dte);
    EXPECT_OK(guard.audit_device_table_image(
        baser, device_image.data(), device_image.size()));

    constexpr CollectionId image_collection = 0x10U;
    std::vector<std::uint8_t> collection_image(
        (static_cast<std::size_t>(image_collection) + 1U) *
            sizeof(std::uint64_t),
        0);
    write_le64(collection_image,
               static_cast<std::size_t>(image_collection) * 8U, 1ULL);
    const std::uint64_t collection_baser_raw =
        (1ULL << 63U) | (4ULL << 56U) | (7ULL << 48U) | 0x80100000ULL;
    const BaserInfo collection_baser = decode_baser(1U, collection_baser_raw);
    EXPECT_OK(guard.audit_collection_table_image(
        collection_baser, collection_image.data(), collection_image.size()));

    constexpr VpeId image_vpe = 0x100U;
    std::vector<std::uint8_t> vpe_image(
        (static_cast<std::size_t>(image_vpe) + 1U) * sizeof(std::uint64_t), 0);
    const std::uint64_t image_vte =
        1ULL | ((0x81000000ULL >> 16U) << 6U);
    write_le64(vpe_image, static_cast<std::size_t>(image_vpe) * 8U, image_vte);
    const std::uint64_t vpe_baser_raw =
        (1ULL << 63U) | (2ULL << 56U) | (7ULL << 48U) | 0x80200000ULL;
    const BaserInfo vpe_baser = decode_baser(2U, vpe_baser_raw);
    EXPECT_OK(guard.audit_vpe_table_image(vpe_baser, vpe_image.data(),
                                          vpe_image.size()));

    const std::vector<std::uint8_t> queue = encode_queue(commands);
    CHECK(queue.size() == commands.size() * kCommandBlockSize);
    EXPECT_OK(guard.audit_command_queue(queue.data(), queue.size()));
}

void test_cross_tenant_pintid_conflict() {
    ItsGuard guard;
    guard.set_memory_map(make_memory_map());
    guard.add_tenant(make_tenant(1U, 8192U, 8255U, 0U));
    guard.add_tenant(make_tenant(2U, 8192U, 8255U, 1U));
    CHECK(guard.assign_device(1U, 0x100U));
    CHECK(guard.assign_device(2U, 0x200U));
    CHECK(guard.assign_collection(1U, 0x10U, 0U));
    CHECK(guard.assign_collection(2U, 0x20U, 1U));

    const std::vector<ItsCommand> commands = {
        make_mapd(0x100U, 3U, 0x80010000ULL),
        make_mapc(0x10U, 0U),
        make_mapti(0x100U, 0U, 8192U, 0x10U),
        make_mapd(0x200U, 3U, 0x80020000ULL),
        make_mapc(0x20U, 1U),
        make_mapti(0x200U, 0U, 8192U, 0x20U),
        make_sync(),
    };

    const Report report = guard.audit_commands(commands);
    EXPECT_CODE(report, Code::PintidOwnerConflict);
    CHECK(!report.accepted());
}

void test_same_pintid_different_device_conflict() {
    ItsGuard guard;
    guard.add_tenant(make_tenant(1U, 8192U, 8255U, 0U));
    CHECK(guard.assign_device(1U, 0x100U));
    CHECK(guard.assign_device(1U, 0x200U));
    CHECK(guard.assign_collection(1U, 0x10U, 0U));

    const std::vector<ItsCommand> commands = {
        make_mapd(0x100U, 2U, 0x80010000ULL),
        make_mapd(0x200U, 2U, 0x80011000ULL),
        make_mapc(0x10U, 0U),
        make_mapti(0x100U, 0U, 8192U, 0x10U),
        make_mapti(0x200U, 1U, 8192U, 0x10U),
        make_sync(),
    };
    const Report report = guard.audit_commands(commands);
    EXPECT_CODE(report, Code::PintidOwnerConflict);
}

void test_event_id_out_of_range() {
    CHECK(!event_id_in_range(8U, 2U));
    CHECK(event_id_in_range(7U, 2U));
    CHECK(event_id_count(0U) == 2U);
    CHECK(event_id_count(3U) == 16U);

    ItsGuard guard;
    guard.add_tenant(make_tenant(1U, 8192U, 8255U, 0U));
    CHECK(guard.assign_device(1U, 0x1000U));
    CHECK(guard.assign_collection(1U, 0x10U, 0U));

    const std::vector<ItsCommand> commands = {
        make_mapd(0x1000U, 2U, 0x80010000ULL),
        make_mapc(0x10U, 0U),
        make_mapti(0x1000U, 8U, 8192U, 0x10U),
        make_sync(),
    };
    const Report report = guard.audit_commands(commands);
    EXPECT_CODE(report, Code::EventIdOutOfRange);
}

void test_itt_in_tenant_writable_memory_and_alignment() {
    ItsGuard guard;
    MemoryMap memory;
    memory.add(MemoryRange{0x90000000ULL, 0x00100000ULL, 1U,
                           MemoryKind::TenantWritable, "tenant-ram"});
    guard.set_memory_map(memory);
    guard.add_tenant(make_tenant(1U, 8192U, 8255U, 0U));
    CHECK(guard.assign_device(1U, 0x1000U));

    const std::vector<ItsCommand> commands = {
        make_mapd(0x1000U, 1U, 0x90001000ULL),
        make_sync(),
    };
    const Report command_report = guard.audit_commands(commands);
    EXPECT_CODE(command_report, Code::IttInTenantWritableMemory);

    DeviceTableEntry unaligned;
    unaligned.device_id = 0x1000U;
    unaligned.valid = true;
    unaligned.size = 0U;
    unaligned.itt_address = 0x80010001ULL;
    const Report table_report =
        guard.audit_device_table(std::vector<DeviceTableEntry>{unaligned});
    EXPECT_CODE(table_report, Code::IttAlignment);
}

void test_itt_overlap_between_devices() {
    ItsGuard guard;
    guard.add_tenant(make_tenant(1U, 8192U, 8255U, 0U));
    CHECK(guard.assign_device(1U, 0x100U));
    CHECK(guard.assign_device(1U, 0x200U));

    DeviceTableEntry first;
    first.device_id = 0x100U;
    first.valid = true;
    first.size = 4U;
    first.itt_address = 0x80010000ULL;
    DeviceTableEntry second;
    second.device_id = 0x200U;
    second.valid = true;
    second.size = 4U;
    second.itt_address = 0x80010100ULL;

    const Report report =
        guard.audit_device_table(std::vector<DeviceTableEntry>{first, second});
    EXPECT_CODE(report, Code::IttOverlap);
}

void test_missing_sync_barrier_warning() {
    ItsGuard guard;
    guard.set_memory_map(make_memory_map());
    guard.add_tenant(make_tenant(1U, 8192U, 8255U, 0U));
    CHECK(guard.assign_device(1U, 0x1000U));
    CHECK(guard.assign_collection(1U, 0x10U, 0U));

    const std::vector<ItsCommand> commands = {
        make_mapd(0x1000U, 3U, 0x80010000ULL),
        make_mapc(0x10U, 0U),
        make_mapti(0x1000U, 1U, 8192U, 0x10U),
    };
    const Report report = guard.audit_commands(commands);
    EXPECT_CODE(report, Code::MissingSyncBarrier);
    CHECK(report.has_warnings());
    CHECK(report.accepted());

    std::vector<ItsCommand> with_barrier = commands;
    with_barrier.push_back(make_sync());
    EXPECT_OK(guard.audit_commands(with_barrier));
}

void test_gicv4_vpe_table_and_vsync() {
    ItsGuard guard;
    guard.set_memory_map(make_memory_map());
    guard.add_tenant(make_tenant(1U, 8192U, 8319U, 0U));
    guard.add_tenant(make_tenant(2U, 8192U, 8319U, 1U));
    CHECK(guard.assign_vpe(1U, 0x100U));
    CHECK(guard.assign_vpe(2U, 0x200U));
    CHECK(guard.assign_device(1U, 0x1000U));

    VpeTableEntry first;
    first.vpe_id = 0x100U;
    first.valid = true;
    first.tenant_id = 1U;
    first.vpt_address = 0x81000000ULL;
    first.vpt_size_bytes = kVptAlignment;
    first.rd_target = 0U;
    VpeTableEntry second;
    second.vpe_id = 0x200U;
    second.valid = true;
    second.tenant_id = 2U;
    second.vpt_address = 0x81010000ULL;
    second.vpt_size_bytes = kVptAlignment;
    second.rd_target = 1U;
    EXPECT_OK(guard.audit_vpe_table(std::vector<VpeTableEntry>{first, second}));

    VpeTableEntry conflicting_tenant;
    conflicting_tenant.vpe_id = 0x100U;
    conflicting_tenant.valid = true;
    conflicting_tenant.tenant_id = 2U;
    conflicting_tenant.vpt_address = 0x81020000ULL;
    conflicting_tenant.vpt_size_bytes = kVptAlignment;
    conflicting_tenant.rd_target = 1U;

    VpeTableEntry overlapping_vpt;
    overlapping_vpt.vpe_id = 0x300U;
    overlapping_vpt.valid = true;
    overlapping_vpt.tenant_id = 1U;
    overlapping_vpt.vpt_address = 0x81000000ULL;
    overlapping_vpt.vpt_size_bytes = kVptAlignment;
    overlapping_vpt.rd_target = 0U;

    VpeTableEntry misaligned_vpt;
    misaligned_vpt.vpe_id = 0x400U;
    misaligned_vpt.valid = true;
    misaligned_vpt.tenant_id = 1U;
    misaligned_vpt.vpt_address = 0x81030004ULL;
    misaligned_vpt.vpt_size_bytes = kVptAlignment;
    misaligned_vpt.rd_target = 0U;

    const Report malicious = guard.audit_vpe_table(std::vector<VpeTableEntry>{
        first, conflicting_tenant, overlapping_vpt, misaligned_vpt});
    EXPECT_CODE(malicious, Code::VpeTenantConflict);
    EXPECT_CODE(malicious, Code::VptOverlap);
    EXPECT_CODE(malicious, Code::VptAlignment);

    const std::uint64_t vprop_raw =
        (1ULL << 63U) | 0x82000000ULL | 0x10U;
    EXPECT_OK(guard.audit_vpropbaser(vprop_raw));
    EXPECT_CODE(guard.audit_vpropbaser(0ULL), Code::VpropBaserInvalid);

    const std::vector<ItsCommand> with_vsync = {
        make_mapd(0x1000U, 3U, 0x80010000ULL),
        make_vmapp(0x100U, 0x81000000ULL, 0U),
        make_vmapti(0x1000U, 0U, 0x100U, 8192U),
        make_vsync(),
    };
    EXPECT_OK(guard.audit_commands(with_vsync));

    std::vector<ItsCommand> missing_vsync = {
        make_mapd(0x1000U, 3U, 0x80010000ULL),
        make_vmapp(0x100U, 0x81000000ULL, 0U),
        make_vmapti(0x1000U, 0U, 0x100U, 8192U),
    };
    const Report barrier_report = guard.audit_commands(missing_vsync);
    EXPECT_CODE(barrier_report, Code::MissingSyncBarrier);
    CHECK(barrier_report.has_warnings());
}

void test_pending_table_out_of_bounds() {
    ItsGuard guard;
    const PendingTableInfo small_table{0x83000000ULL, 1ULL, kVptAlignment,
                                       kMinLpiIntId, 1U};
    EXPECT_OK(guard.audit_pending_table(small_table, std::vector<std::uint32_t>{8192U}));
    EXPECT_CODE(guard.audit_pending_table(small_table,
                                          std::vector<std::uint32_t>{8200U}),
                Code::PendingTableOutOfBounds);

    const PendingTableInfo misaligned{0x83001000ULL, 4096ULL, kVptAlignment,
                                      kMinLpiIntId, 1U};
    EXPECT_CODE(guard.audit_pending_table(misaligned,
                                         std::vector<std::uint32_t>{8192U}),
                Code::PendingTableAlignment);
}

void test_lpi_quota_rejection() {
    ItsGuard guard;
    guard.add_tenant(make_tenant(1U, 8192U, 8200U, 0U));
    CHECK(guard.assign_device(1U, 0x1000U));
    CHECK(guard.assign_collection(1U, 0x10U, 0U));

    const std::vector<ItsCommand> commands = {
        make_mapd(0x1000U, 3U, 0x80010000ULL),
        make_mapc(0x10U, 0U),
        make_mapti(0x1000U, 0U, 8201U, 0x10U),
        make_sync(),
    };
    EXPECT_CODE(guard.audit_commands(commands), Code::LpiOutsideQuota);

    const std::vector<ItsCommand> low_lpi = {
        make_mapd(0x1000U, 3U, 0x80010000ULL),
        make_mapc(0x10U, 0U),
        make_mapti(0x1000U, 0U, 8191U, 0x10U),
        make_sync(),
    };
    EXPECT_CODE(guard.audit_commands(low_lpi), Code::LpiIdTooLow);
}

} // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*test)();
    };

    const std::vector<TestCase> tests = {
        {"compliant MAPD/MAPC/MAPTI/SYNC and codecs", test_compliant_mapd_mapc_mapti_sync},
        {"cross-tenant pINTID conflict", test_cross_tenant_pintid_conflict},
        {"same pINTID different DeviceID conflict", test_same_pintid_different_device_conflict},
        {"EventID out of range", test_event_id_out_of_range},
        {"ITT in tenant-writable memory and alignment",
         test_itt_in_tenant_writable_memory_and_alignment},
        {"overlapping ITT physical pages", test_itt_overlap_between_devices},
        {"missing SYNC barrier warning", test_missing_sync_barrier_warning},
        {"GICv4 VPE/VPT/VPROPBASER and VSYNC", test_gicv4_vpe_table_and_vsync},
        {"LPI Pending Table bounds", test_pending_table_out_of_bounds},
        {"LPI quota and minimum identifier", test_lpi_quota_rejection},
    };

    for (const TestCase& test_case : tests) {
        std::cout << "[ RUN      ] " << test_case.name << '\n';
        test_case.test();
        std::cout << "[ DONE     ] " << test_case.name << '\n';
    }

    std::cout << "checks=" << g_checks << " failures=" << g_failures << '\n';
    return g_failures == 0 ? 0 : 1;
}
