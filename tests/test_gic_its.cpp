#include "gic_its/gicv3_its.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

using namespace gic_its;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(cond)) {                                                                       \
            ++g_failures;                                                                    \
            std::printf("  CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                                    \
    } while (0)

void send_command(GicIts& its, const CommandBytes& command) {
    CHECK(its.enqueue(command));
    CHECK(its.process_queue() == 1U);
}

void test_full_mapd_mapc_mapti_msi_ack() {
    std::printf("[RUN] full MAPD -> MAPC -> MAPTI -> MSI -> ACK chain\n");

    GicIts its;
    constexpr std::uint64_t kRd0Base = 0xA0000000ULL;
    std::uint32_t rd0 = its.add_redistributor(kRd0Base, kDefaultLpiCount);
    CHECK(rd0 == 0U);

    // MAPD: DeviceID 0x1234, ITT at 0x80000000, Size=3 -> 4 EventID bits.
    send_command(its, make_mapd_command(0x1234U, 0x80000000ULL, 3U));
    const DeviceTableEntry* device = its.find_device(0x1234U);
    CHECK(device != nullptr);
    CHECK(device->valid);
    CHECK(device->size_field == 3U);
    CHECK(device->event_id_limit() == 16U);
    CHECK(device->itt_base == 0x80000000ULL);
    CHECK(its.read_creadr() == kItsCommandBytes);

    // MAPC: ICID 0 routes to Redistributor at kRd0Base.
    send_command(its, make_mapc_command(0U, kRd0Base));
    const CollectionEntry* collection = its.find_collection(0U);
    CHECK(collection != nullptr);
    CHECK(collection->valid);
    CHECK(collection->rd_index == 0U);
    CHECK(its.read_creadr() == 2U * kItsCommandBytes);

    // MAPTI: (0x1234, EventID 0) -> LPI 8192, ICID 0.
    send_command(its, make_mapti_command(0x1234U, 0U, kLpiMinIntid, 0U));
    IttEntry translation{};
    CHECK(its.find_itte(0x1234U, 0U, translation));
    CHECK(translation.intid == kLpiMinIntid);
    CHECK(translation.icid == 0U);
    CHECK(its.counters().mapti_mapped == 1U);
    CHECK(its.read_creadr() == 3U * kItsCommandBytes);

    Redistributor& redistributor = its.redistributor(rd0);
    redistributor.write_config(kLpiMinIntid, make_lpi_config(true, 0x20U));
    redistributor.set_enable_lpis(true);
    redistributor.set_running_priority(0xFFU);

    MsiResult msi = its.translate_msi(0x1234U, 0U);
    CHECK(msi.delivered());
    CHECK(msi.status == MsiStatus::Delivered);
    CHECK(msi.intid == kLpiMinIntid);
    CHECK(msi.icid == 0U);
    CHECK(msi.rd_index == 0U);
    CHECK(redistributor.is_pending(kLpiMinIntid));
    CHECK(its.counters().msi_delivered == 1U);

    std::optional<std::uint32_t> ack = redistributor.ack_highest_lpi();
    CHECK(ack.has_value());
    CHECK(ack.value() == kLpiMinIntid);
    CHECK(!redistributor.is_pending(kLpiMinIntid));
    CHECK(!redistributor.ack_highest_lpi().has_value());
    CHECK(redistributor.ack_count() == 1U);
    // Three queued ITS commands (MAPD/MAPC/MAPTI); the MSI doorbell and ACK
    // are not queue entries.
    CHECK(its.read_creadr() == 3U * kItsCommandBytes);
    CHECK(its.counters().commands_consumed == 3U);
    CHECK(std::string(gic_its_version()).find("gicv3-its-model") !=
          std::string::npos);
}

void test_wire_format_and_64byte_queue() {
    std::printf("[RUN] canonical LE wire offsets through a 64-byte ring\n");

    // The task's minimal ring is exactly two 32-byte command slots; commands
    // are enqueued and consumed one at a time so the pointers wrap.
    GicIts its(64U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0x20000000ULL, 256U);
    std::uint64_t rd_base = its.redistributor(rd0).gicr_base();

    // Hand-encoded MAPD using the architecture field positions rather than
    // the builder helpers: opcode at byte 0, DeviceID at byte 8, ITT page
    // number in word2 bits [51:0], Size in word2 bits [63:60].
    CommandBytes mapd{};
    mapd[0] = 0x08U;
    le_store32(mapd.data() + 8, 0x42U);
    le_store64(mapd.data() + 16,
               (0x98000000ULL >> 12) | (static_cast<std::uint64_t>(3U) << 60));
    CHECK(its.enqueue(mapd));
    CHECK(its.process_queue() == 1U);
    const DeviceTableEntry* device = its.find_device(0x42U);
    CHECK(device != nullptr);
    CHECK(device->size_field == 3U);
    CHECK(device->event_id_limit() == 16U);
    CHECK(device->itt_base == 0x98000000ULL);

    // Hand-encoded MAPC: ICID at byte 8 bits [15:0], target RD base at byte
    // 16 as a full little-endian 64-bit address.
    CommandBytes mapc{};
    mapc[0] = 0x09U;
    le_store16(mapc.data() + 8, 0U);
    le_store64(mapc.data() + 16, rd_base);
    CHECK(its.enqueue(mapc));
    CHECK(its.process_queue() == 1U);
    CHECK(its.find_collection(0U) != nullptr);

    // Hand-encoded MAPTI: EventID at byte 16, pINTID at byte 20, ICID at
    // byte 24.
    CommandBytes mapti{};
    mapti[0] = 0x0AU;
    le_store32(mapti.data() + 8, 0x42U);
    le_store32(mapti.data() + 16, 5U);
    le_store32(mapti.data() + 20, kLpiMinIntid);
    le_store16(mapti.data() + 24, 0U);
    CHECK(its.enqueue(mapti));
    CHECK(its.process_queue() == 1U);
    IttEntry translation{};
    CHECK(its.find_itte(0x42U, 5U, translation));
    CHECK(translation.intid == kLpiMinIntid);
    CHECK(translation.icid == 0U);
    CHECK(its.counters().commands_consumed == 3U);
    CHECK(its.read_creadr() == kItsCommandBytes);

    Redistributor& rd = its.redistributor(rd0);
    rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x30U));
    rd.set_enable_lpis(true);
    rd.set_running_priority(0xFFU);
    MsiResult msi = its.translate_msi(0x42U, 5U);
    CHECK(msi.delivered());
    CHECK(msi.intid == kLpiMinIntid);
    CHECK(rd.ack_highest_lpi().value() == kLpiMinIntid);
}

void test_bounds_and_illegal_commands() {
    std::printf("[RUN] EventID/pINTID/IDbits bounds and illegal commands\n");

    GicIts its(256U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0xB0000000ULL, 4096U);
    send_command(its, make_mapd_command(7U, 0x90000000ULL, 2U));
    send_command(its, make_mapc_command(0U, 0xB0000000ULL));

    // Size=2 => EventID range [0, 7]; EventID 8 is out of range and the
    // range check happens before ITT lookup.
    MsiResult out_of_range = its.translate_msi(7U, 8U);
    CHECK(out_of_range.status == MsiStatus::EventOutOfRange);
    CHECK(its.counters().msi_event_out_of_range == 1U);
    CHECK(!its.redistributor(rd0).is_pending(kLpiMinIntid));

    // MAPTI with EventID beyond the declared Size is rejected.
    its.dispatch(make_mapti_command(7U, 8U, kLpiMinIntid, 0U));
    CHECK(its.counters().mapti_bad_event == 1U);
    IttEntry entry{};
    CHECK(!its.find_itte(7U, 8U, entry));

    // pINTID below the LPI base is rejected.
    its.dispatch(make_mapti_command(7U, 0U, 1024U, 0U));
    CHECK(its.counters().mapti_bad_intid == 1U);
    CHECK(!its.find_itte(7U, 0U, entry));

    // pINTID outside the configured IDbits range is rejected (id_bits=16).
    its.dispatch(make_mapti_command(7U, 1U, 70000U, 0U));
    CHECK(its.counters().mapti_bad_idbits == 1U);
    CHECK(!its.find_itte(7U, 1U, entry));

    // MAPTI for an unknown DeviceID is rejected.
    its.dispatch(make_mapti_command(99U, 0U, kLpiMinIntid, 0U));
    CHECK(its.counters().mapti_bad_device == 1U);

    // MAPTI referencing an unmapped ICID is rejected.
    its.dispatch(make_mapti_command(7U, 0U, kLpiMinIntid, 42U));
    CHECK(its.counters().mapti_bad_collection == 1U);
    CHECK(!its.find_itte(7U, 0U, entry));

    // MAPC targeting an unregistered Redistributor base is rejected.
    its.dispatch(make_mapc_command(5U, 0xDEAD0000ULL));
    CHECK(its.counters().mapc_bad_target == 1U);
    CHECK(its.find_collection(5U) == nullptr);

    // Unknown opcode is silently dropped and counted.
    its.dispatch(make_raw_opcode_command(0x7FU));
    CHECK(its.counters().unknown_opcode == 1U);

    // Doorbell validation order: unknown device, then missing translation.
    CHECK(its.translate_msi(99U, 0U).status == MsiStatus::InvalidDevice);
    CHECK(its.translate_msi(7U, 3U).status == MsiStatus::NoTranslation);
    CHECK(its.counters().msi_bad_device == 1U);
    CHECK(its.counters().msi_no_translation == 1U);

    // The model keeps working after all the rejected traffic.
    send_command(its, make_mapti_command(7U, 0U, kLpiMinIntid, 0U));
    CHECK(its.counters().mapti_mapped == 1U);
    Redistributor& rd = its.redistributor(rd0);
    rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x10U));
    rd.set_enable_lpis(true);
    rd.set_running_priority(0xFFU);
    CHECK(its.translate_msi(7U, 0U).delivered());
    std::optional<std::uint32_t> ack = rd.ack_highest_lpi();
    CHECK(ack.has_value());
    CHECK(ack.value() == kLpiMinIntid);
    CHECK(its.counters().errors > 0U);
}

void test_movi_cross_core_migration() {
    std::printf("[RUN] MOVI migrates translation and pending bit across cores\n");

    GicIts its(512U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0xC0000000ULL, 4096U);
    std::uint32_t rd1 = its.add_redistributor(0xC1000000ULL, 4096U);
    send_command(its, make_mapd_command(1U, 0x91000000ULL, 3U));
    send_command(its, make_mapc_command(0U, 0xC0000000ULL));
    send_command(its, make_mapc_command(1U, 0xC1000000ULL));
    send_command(its, make_mapti_command(1U, 2U, kLpiMinIntid, 0U));

    Redistributor* rds[2] = {&its.redistributor(rd0),
                             &its.redistributor(rd1)};
    for (Redistributor* rd : rds) {
        rd->write_config(kLpiMinIntid, make_lpi_config(true, 0x10U));
        rd->set_enable_lpis(true);
        rd->set_running_priority(0xFFU);
    }

    MsiResult msi = its.translate_msi(1U, 2U);
    CHECK(msi.delivered());
    CHECK(msi.rd_index == 0U);
    CHECK(rds[0]->is_pending(kLpiMinIntid));
    CHECK(!rds[1]->is_pending(kLpiMinIntid));

    // MOVI of a missing translation is counted and changes nothing.
    its.dispatch(make_movi_command(1U, 9U, 1U));
    CHECK(its.counters().movi_missing == 1U);

    // MOVI to an unmapped ICID is rejected atomically.
    its.dispatch(make_movi_command(1U, 2U, 7U));
    CHECK(its.counters().movi_bad_collection == 1U);
    IttEntry entry{};
    CHECK(its.find_itte(1U, 2U, entry));
    CHECK(entry.icid == 0U);
    CHECK(rds[0]->is_pending(kLpiMinIntid));
    CHECK(!rds[1]->is_pending(kLpiMinIntid));

    // Real migration: mapping ICID 0 -> ICID 1 and pending bit moves RD0->RD1.
    send_command(its, make_movi_command(1U, 2U, 1U));
    CHECK(its.counters().movi_ok == 1U);
    CHECK(its.find_itte(1U, 2U, entry));
    CHECK(entry.icid == 1U);
    CHECK(!rds[0]->is_pending(kLpiMinIntid));
    CHECK(rds[1]->is_pending(kLpiMinIntid));

    CHECK(!rds[0]->ack_highest_lpi().has_value());
    std::optional<std::uint32_t> ack = rds[1]->ack_highest_lpi();
    CHECK(ack.has_value());
    CHECK(ack.value() == kLpiMinIntid);
    CHECK(!rds[1]->is_pending(kLpiMinIntid));
}

void test_movall_migration_and_priority_order() {
    std::printf("[RUN] MOVALL moves whole collection pending state\n");

    GicIts its(1024U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0xD0000000ULL, 4096U);
    std::uint32_t rd1 = its.add_redistributor(0xD1000000ULL, 4096U);
    send_command(its, make_mapd_command(2U, 0x92000000ULL, 4U));
    send_command(its, make_mapc_command(0U, 0xD0000000ULL));
    send_command(its, make_mapc_command(1U, 0xD1000000ULL));
    send_command(its, make_mapti_command(2U, 0U, 8192U, 0U));
    send_command(its, make_mapti_command(2U, 1U, 8193U, 0U));
    send_command(its, make_mapti_command(2U, 2U, 8194U, 1U));

    Redistributor* rds[2] = {&its.redistributor(rd0),
                             &its.redistributor(rd1)};
    // 8192 priority 0x30, 8193 priority 0x10 (highest), 8194 priority 0x20.
    const std::uint32_t intids[3] = {8192U, 8193U, 8194U};
    const std::uint8_t priorities[3] = {0x30U, 0x10U, 0x20U};
    for (Redistributor* rd : rds) {
        for (std::size_t i = 0; i < 3U; ++i) {
            rd->write_config(intids[i], make_lpi_config(true, priorities[i]));
        }
        rd->set_enable_lpis(true);
        rd->set_running_priority(0xFFU);
    }

    CHECK(its.translate_msi(2U, 0U).delivered());
    CHECK(its.translate_msi(2U, 1U).delivered());
    CHECK(its.translate_msi(2U, 2U).delivered());
    CHECK(rds[0]->is_pending(8192U));
    CHECK(rds[0]->is_pending(8193U));
    CHECK(!rds[0]->is_pending(8194U));
    CHECK(rds[1]->is_pending(8194U));

    send_command(its, make_movall_command(0U, 1U));
    CHECK(its.counters().movall_ok == 1U);
    CHECK(its.counters().movall_entries_moved == 2U);

    IttEntry entry{};
    CHECK(its.find_itte(2U, 0U, entry) && entry.icid == 1U);
    CHECK(its.find_itte(2U, 1U, entry) && entry.icid == 1U);
    CHECK(its.find_itte(2U, 2U, entry) && entry.icid == 1U);

    CHECK(!rds[0]->is_pending(8192U));
    CHECK(!rds[0]->is_pending(8193U));
    CHECK(rds[1]->is_pending(8192U));
    CHECK(rds[1]->is_pending(8193U));
    CHECK(rds[1]->is_pending(8194U));

    // Arbitration on the destination core follows priority order.
    CHECK(rds[1]->ack_highest_lpi().value() == 8193U);
    CHECK(rds[1]->ack_highest_lpi().value() == 8194U);
    CHECK(rds[1]->ack_highest_lpi().value() == 8192U);
    CHECK(!rds[1]->ack_highest_lpi().has_value());

    its.dispatch(make_movall_command(0U, 99U));
    CHECK(its.counters().movall_bad_collection == 1U);
}

void test_inv_cache_coherence() {
    std::printf("[RUN] INV/INVALL LPI config cache coherence\n");

    GicIts its(512U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0xE0000000ULL, 4096U);
    send_command(its, make_mapd_command(3U, 0x93000000ULL, 3U));
    send_command(its, make_mapc_command(0U, 0xE0000000ULL));
    send_command(its, make_mapti_command(3U, 0U, kLpiMinIntid, 0U));

    Redistributor& rd = its.redistributor(rd0);
    rd.set_enable_lpis(true);
    rd.set_running_priority(0xFFU);
    rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x20U));

    // First delivery + ACK loads the configuration cache with the enabled
    // byte.
    CHECK(its.translate_msi(3U, 0U).delivered());
    CHECK(rd.ack_highest_lpi().value() == kLpiMinIntid);
    CHECK(rd.cached_config(kLpiMinIntid) == make_lpi_config(true, 0x20U));

    // Change PROPBASER memory to disabled but issue no INV: the cached old
    // (enabled) configuration must still be used.
    rd.write_config(kLpiMinIntid, make_lpi_config(false, 0x20U));
    CHECK(rd.cached_config(kLpiMinIntid) == make_lpi_config(true, 0x20U));
    CHECK(its.translate_msi(3U, 0U).delivered());
    std::optional<std::uint32_t> stale_ack = rd.ack_highest_lpi();
    CHECK(stale_ack.has_value());
    CHECK(stale_ack.value() == kLpiMinIntid);
    CHECK(rd.ack_count() == 2U);

    // Re-pend and invalidate the single translation's LPI config cache.
    CHECK(its.translate_msi(3U, 0U).delivered());
    CHECK(rd.is_pending(kLpiMinIntid));
    send_command(its, make_inv_command(3U, 0U));
    CHECK(its.counters().inv_ok == 1U);

    // The cache now reloads the disabled memory byte: ACK is blocked and the
    // pending bit remains set.
    CHECK(!rd.ack_highest_lpi().has_value());
    CHECK(rd.is_pending(kLpiMinIntid));

    // Re-enable in memory and flush the whole collection cache with INVALL.
    rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x20U));
    send_command(its, make_invall_command(0U));
    CHECK(its.counters().invall_ok == 1U);
    std::optional<std::uint32_t> fresh_ack = rd.ack_highest_lpi();
    CHECK(fresh_ack.has_value());
    CHECK(fresh_ack.value() == kLpiMinIntid);
    CHECK(!rd.is_pending(kLpiMinIntid));

    // INV/INVALL on invalid targets are counted and never crash.
    its.dispatch(make_inv_command(3U, 7U));
    CHECK(its.counters().inv_missing == 1U);
    its.dispatch(make_invall_command(42U));
    CHECK(its.counters().invall_bad_collection == 1U);
}

void test_arbitration_gates() {
    std::printf("[RUN] EnableLPIs / priority gates and arbitration\n");

    GicIts its(256U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0xF0000000ULL, 4096U);
    Redistributor& rd = its.redistributor(rd0);

    rd.write_config(8192U, make_lpi_config(true, 0x40U));
    rd.write_config(8193U, make_lpi_config(true, 0x10U));
    rd.write_config(8194U, make_lpi_config(false, 0x20U));
    rd.set_running_priority(0xFFU);
    CHECK(rd.set_pending(8192U));
    CHECK(rd.set_pending(8193U));
    CHECK(rd.set_pending(8194U));

    // GICR_CTLR.EnableLPIs == 0 blocks delivery.
    CHECK(!rd.ack_highest_lpi().has_value());
    CHECK(rd.is_pending(8192U) && rd.is_pending(8193U) &&
          rd.is_pending(8194U));

    rd.set_enable_lpis(true);
    // Highest priority pending enabled LPI wins; disabled 8194 is skipped.
    CHECK(rd.ack_highest_lpi().value() == 8193U);
    CHECK(rd.ack_highest_lpi().value() == 8192U);
    CHECK(rd.is_pending(8194U));

    // Running priority 0x20 is higher than LPI priority 0x40 (smaller value is
    // higher priority), so 8192 cannot be delivered.
    rd.set_running_priority(0x20U);
    CHECK(rd.set_pending(8192U));
    CHECK(!rd.ack_highest_lpi().has_value());
    CHECK(rd.is_pending(8192U));

    // Lower the running priority threshold to 0x50: 0x40 is now strictly
    // higher and the LPI is delivered.
    rd.set_running_priority(0x50U);
    CHECK(rd.ack_highest_lpi().value() == 8192U);

    // Pending bitmap bounds.
    CHECK(!rd.set_pending(5000U));
    CHECK(!rd.set_pending(20000U));
    CHECK(rd.pending_count() == 1U);  // only disabled 8194 remains pending
}

void test_queue_ring_registers_and_wrap() {
    std::printf("[RUN] CBASER/CREADR/CWRITER ring, wrap and overflow\n");

    // A 64-byte ring holds two 32-byte slots; the pointer-equality convention
    // reserves one free slot, so commands are consumed interleaved.
    GicIts tiny(64U, 16U);
    CHECK(tiny.queue_size_bytes() == 64U);
    CHECK(tiny.read_cbaser() == 0U);
    CHECK(tiny.read_creadr() == 0U);
    CHECK(tiny.read_cwriter() == 0U);

    CHECK(tiny.enqueue(make_sync_command()));
    CHECK(tiny.read_cwriter() == kItsCommandBytes);
    CHECK(tiny.process_queue() == 1U);
    CHECK(tiny.read_creadr() == kItsCommandBytes);
    CHECK(tiny.counters().sync_count == 1U);

    // Second command wraps the writer/reader offsets back to zero.
    CHECK(tiny.enqueue(make_sync_command()));
    CHECK(tiny.read_cwriter() == 0U);
    CHECK(tiny.process_queue() == 1U);
    CHECK(tiny.read_creadr() == 0U);
    CHECK(tiny.counters().sync_count == 2U);

    // One accepted command plus a rejected full-ring enqueue.
    CHECK(tiny.enqueue(make_sync_command()));
    CHECK(!tiny.enqueue(make_sync_command()));
    CHECK(tiny.counters().queue_full == 1U);
    CHECK(tiny.process_queue() == 1U);
    CHECK(tiny.counters().sync_count == 3U);

    // Batch drain of several commands at once.
    GicIts batch(256U, 16U);
    for (std::size_t i = 0; i < 3U; ++i) {
        CHECK(batch.enqueue(make_sync_command()));
    }
    CHECK(batch.read_cwriter() == 3U * kItsCommandBytes);
    CHECK(batch.process_queue() == 3U);
    CHECK(batch.read_creadr() == 3U * kItsCommandBytes);
    CHECK(batch.counters().sync_count == 3U);

    // Register-level kick: place raw little-endian bytes in queue memory and
    // advance GITS_CWRITER, exactly like a driver ringing the doorbell.
    GicIts raw(128U, 16U);
    CommandBytes sync = make_sync_command();
    std::copy(sync.begin(), sync.end(), raw.queue_memory().begin());
    raw.write_cwriter(static_cast<std::uint64_t>(kItsCommandBytes));
    CHECK(raw.read_cwriter() == kItsCommandBytes);
    CHECK(raw.process_queue() == 1U);
    CHECK(raw.counters().sync_count == 1U);
    CHECK(raw.read_creadr() == kItsCommandBytes);

    // Writing GITS_CBASER shadows the register and resets queue pointers.
    raw.write_cbaser(0x80000000ULL | 0xFULL);
    CHECK(raw.read_cbaser() == (0x80000000ULL | 0xFULL));
    CHECK(raw.read_creadr() == 0U);
    CHECK(raw.read_cwriter() == 0U);
}

void test_mapi_path() {
    std::printf("[RUN] MAPI maps pINTID equal to EventID\n");

    GicIts its(256U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0x1A000000ULL, 4096U);
    // Size=13 => 14 EventID bits => limit 16384, so EventID 8192 is valid.
    send_command(its, make_mapd_command(5U, 0x94000000ULL, 13U));
    send_command(its, make_mapc_command(0U, 0x1A000000ULL));
    send_command(its, make_mapi_command(5U, kLpiMinIntid, 0U));

    IttEntry entry{};
    CHECK(its.find_itte(5U, kLpiMinIntid, entry));
    CHECK(entry.intid == kLpiMinIntid);
    CHECK(entry.icid == 0U);

    Redistributor& rd = its.redistributor(rd0);
    rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x20U));
    rd.set_enable_lpis(true);
    rd.set_running_priority(0xFFU);
    CHECK(its.translate_msi(5U, kLpiMinIntid).delivered());
    CHECK(rd.ack_highest_lpi().value() == kLpiMinIntid);

    // MAPI with a small EventID implies pINTID < 8192 and is rejected.
    its.dispatch(make_mapi_command(5U, 100U, 0U));
    CHECK(its.counters().mapti_bad_intid == 1U);
}

void test_discard_clear_and_unmap() {
    std::printf("[RUN] DISCARD/CLEAR and MAPD/MAPC unbind\n");

    GicIts its(256U, 16U);
    std::uint32_t rd0 = its.add_redistributor(0x1B000000ULL, 4096U);
    send_command(its, make_mapd_command(4U, 0x95000000ULL, 2U));
    send_command(its, make_mapc_command(0U, 0x1B000000ULL));
    send_command(its, make_mapti_command(4U, 1U, kLpiMinIntid, 0U));

    Redistributor& rd = its.redistributor(rd0);
    rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x20U));
    rd.set_enable_lpis(true);
    rd.set_running_priority(0xFFU);

    CHECK(its.translate_msi(4U, 1U).delivered());
    CHECK(rd.is_pending(kLpiMinIntid));

    // DISCARD removes the ITT translation; the pending bitmap is independent.
    send_command(its, make_discard_command(4U, 1U));
    CHECK(its.counters().discard_ok == 1U);
    IttEntry entry{};
    CHECK(!its.find_itte(4U, 1U, entry));
    CHECK(rd.is_pending(kLpiMinIntid));
    CHECK(its.translate_msi(4U, 1U).status == MsiStatus::NoTranslation);

    // Re-map; CLEAR drops the pending bit while keeping the translation.
    send_command(its, make_mapti_command(4U, 1U, kLpiMinIntid, 0U));
    CHECK(its.translate_msi(4U, 1U).delivered());
    CHECK(rd.is_pending(kLpiMinIntid));
    send_command(its, make_clear_command(4U, 1U));
    CHECK(its.counters().clear_ok == 1U);
    CHECK(!rd.is_pending(kLpiMinIntid));
    CHECK(its.find_itte(4U, 1U, entry));

    its.dispatch(make_discard_command(4U, 9U));
    CHECK(its.counters().discard_missing == 1U);
    its.dispatch(make_clear_command(4U, 9U));
    CHECK(its.counters().clear_missing == 1U);

    // MAPD unbind removes the device and all of its ITT entries.
    send_command(its, make_mapd_unmap_command(4U));
    CHECK(its.counters().mapd_unmapped == 1U);
    CHECK(its.find_device(4U) == nullptr);
    CHECK(!its.find_itte(4U, 1U, entry));
    CHECK(its.translate_msi(4U, 1U).status == MsiStatus::InvalidDevice);

    // MAPC unbind removes the collection; a lingering translation then fails
    // collection resolution at doorbell time.
    send_command(its, make_mapd_command(6U, 0x96000000ULL, 2U));
    send_command(its, make_mapc_command(3U, 0x1B000000ULL));
    send_command(its, make_mapti_command(6U, 0U, kLpiMinIntid, 3U));
    send_command(its, make_mapc_unmap_command(3U));
    CHECK(its.counters().mapc_unmapped == 1U);
    CHECK(its.find_collection(3U) == nullptr);
    CHECK(its.translate_msi(6U, 0U).status == MsiStatus::InvalidCollection);
}

void test_random_garbage_never_crashes() {
    std::printf("[RUN] randomized malformed/unknown command robustness\n");

    GicIts its(512U, 16U);
    its.add_redistributor(0x1C000000ULL, 4096U);

    std::uint32_t state = 0x12345678U;
    auto next_random = [&state]() -> std::uint32_t {
        state = state * 1664525U + 1013904223U;
        return state;
    };

    constexpr std::size_t kIterations = 400U;
    for (std::size_t i = 0; i < kIterations; ++i) {
        CommandBytes command{};
        for (std::uint8_t& byte : command) {
            byte = static_cast<std::uint8_t>(next_random() >> 24);
        }
        command[0] = static_cast<std::uint8_t>(next_random() & 0x1FU);
        its.dispatch(command);
    }
    CHECK(its.counters().commands_consumed == kIterations);

    // A clean, fully valid chain still works after the garbage stream.
    send_command(its, make_mapd_command(0xABCDEFFFU, 0x97000000ULL, 3U));
    send_command(its, make_mapc_command(0U, 0x1C000000ULL));
    send_command(its,
                 make_mapti_command(0xABCDEFFFU, 0U, kLpiMinIntid, 0U));
    Redistributor& rd = its.redistributor(0U);
    rd.write_config(kLpiMinIntid, make_lpi_config(true, 0x20U));
    rd.set_enable_lpis(true);
    rd.set_running_priority(0xFFU);
    CHECK(its.translate_msi(0xABCDEFFFU, 0U).delivered());
    CHECK(rd.ack_highest_lpi().value() == kLpiMinIntid);
}

}  // namespace

int main() {
    std::printf("gic_its unit tests (C++17, zero external dependencies)\n");

    test_full_mapd_mapc_mapti_msi_ack();
    test_wire_format_and_64byte_queue();
    test_bounds_and_illegal_commands();
    test_movi_cross_core_migration();
    test_movall_migration_and_priority_order();
    test_inv_cache_coherence();
    test_arbitration_gates();
    test_queue_ring_registers_and_wrap();
    test_mapi_path();
    test_discard_clear_and_unmap();
    test_random_garbage_never_crashes();

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
