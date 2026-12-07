#include "cell/isolation/isolation_arbitrator.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using cell::isolation::AcceptedDmaCommand;
using cell::isolation::ArbitratorConfig;
using cell::isolation::BusAccessKind;
using cell::isolation::BusAccessRequest;
using cell::isolation::BusMaster;
using cell::isolation::DmaCommand;
using cell::isolation::DmaDirection;
using cell::isolation::DmaQueueKind;
using cell::isolation::FaultCode;
using cell::isolation::IsolationArbitrator;
using cell::isolation::IsolationState;
using cell::isolation::MfcSr1Write;
using cell::isolation::SlbEntry;
using cell::isolation::dma_alignment_valid;
using cell::isolation::dma_size_valid;
using cell::isolation::is_known_dma_opcode;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected,
                const char* expression, const char* file, int line) {
    ++g_check_count;
    if (!(actual == expected)) {
        ++g_failure_count;
        std::cerr << file << ':' << line << " CHECK_EQ failed: " << expression
                  << " (actual vs expected)\n";
    }
}

void checkTrue(bool condition, const char* expression, const char* file, int line) {
    ++g_check_count;
    if (!condition) {
        ++g_failure_count;
        std::cerr << file << ':' << line << " CHECK failed: " << expression << '\n';
    }
}

#define CHECK(condition) checkTrue(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) \
    checkEqual((actual), (expected), #actual " == " #expected, __FILE__, __LINE__)

constexpr std::uint64_t kRwEffectiveAddress = 0x0000000100001000ULL;
constexpr std::uint64_t kReadOnlyEffectiveAddress = 0x0000000110001000ULL;
constexpr std::uint64_t kMissingEffectiveAddress = 0x0000000200001000ULL;
constexpr std::uint32_t kIsolationContext = 0x1000u;
constexpr std::uint8_t kIsolationClass = 7;

std::vector<std::uint8_t> makePattern(std::uint32_t bytes, std::uint8_t seed = 0x5A) {
    std::vector<std::uint8_t> pattern(bytes);
    for (std::uint32_t index = 0; index < bytes; ++index) {
        pattern[index] = static_cast<std::uint8_t>(seed + static_cast<unsigned>(index) * 7u);
    }
    return pattern;
}

ArbitratorConfig makeConfig(std::uint32_t local_store_bytes = 4096) {
    ArbitratorConfig config;
    config.local_store_bytes = local_store_bytes;
    return config;
}

bool trustSr1(IsolationArbitrator& arbitrator,
             std::uint32_t value = cell::isolation::kDefaultSr1PrivilegeBit |
                                   cell::isolation::kDefaultSr1IsolationBit) {
    MfcSr1Write write;
    write.value = value;
    write.writer = BusMaster::MfcEngine;
    write.trusted_privileged_write_path = true;
    return arbitrator.write_mfc_sr1(write).accepted;
}

SlbEntry makeSlbEntry(std::uint64_t effective_address, std::uint32_t context_id,
                       std::uint8_t class_id, bool readable = true, bool writable = true) {
    SlbEntry entry;
    entry.valid = true;
    entry.effective_segment_id = effective_address >> 28;
    entry.translated_base = (entry.effective_segment_id << 28) | (1ULL << 32);
    entry.context_id = context_id;
    entry.class_id = class_id;
    entry.readable = readable;
    entry.writable = writable;
    entry.executable = false;
    return entry;
}

DmaCommand makeGetCommand() {
    DmaCommand command;
    command.effective_address = kRwEffectiveAddress;
    command.local_store_address = 0x100;
    command.size = 64;
    command.tag = 1;
    command.opcode = 0x40;
    command.direction = DmaDirection::LoadToLocalStore;
    command.queue = DmaQueueKind::Spu;
    command.source = BusMaster::SpeCore;
    command.context_id = kIsolationContext;
    command.class_id = kIsolationClass;
    return command;
}

void testAlignmentRules() {
    CHECK(dma_size_valid(1));
    CHECK(dma_size_valid(2));
    CHECK(dma_size_valid(8));
    CHECK(dma_size_valid(16));
    CHECK(dma_size_valid(16u * 1024u));
    CHECK(!dma_size_valid(0));
    CHECK(!dma_size_valid(16u * 1024u + 1u));

    CHECK(dma_alignment_valid(1, 0x12345ULL, 0x7));
    CHECK(dma_alignment_valid(2, 0x12342ULL, 0x8));
    CHECK(!dma_alignment_valid(2, 0x12341ULL, 0x8));
    CHECK(dma_alignment_valid(4, 0x1000ULL, 0x100));
    CHECK(dma_alignment_valid(8, 0x1008ULL, 0x108));
    CHECK(dma_alignment_valid(16, 0x1000ULL, 0x100));
    CHECK(!dma_alignment_valid(16, 0x1001ULL, 0x100));
    CHECK(!dma_alignment_valid(16, 0x1000ULL, 0x101));
    CHECK(!dma_alignment_valid(12, 0x1000ULL, 0x100));
    CHECK(is_known_dma_opcode(0x40, DmaDirection::LoadToLocalStore));
    CHECK(is_known_dma_opcode(0x20, DmaDirection::StoreFromLocalStore));
    CHECK(!is_known_dma_opcode(0x40, DmaDirection::StoreFromLocalStore));
    CHECK(!is_known_dma_opcode(0x99, DmaDirection::LoadToLocalStore));
}

void testDmaQueueBasicsAndPrivilege() {
    ArbitratorConfig config;
    config.enforce_slb = false;
    IsolationArbitrator arbitrator(config);

    DmaCommand command;
    command.effective_address = 0x2000ULL;
    command.local_store_address = 0x00;
    command.size = 64;
    command.tag = 3;

    AcceptedDmaCommand accepted;
    auto result = arbitrator.submit_dma_command(command, &accepted);
    CHECK(result);
    CHECK_EQ(result.fault, FaultCode::None);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 1u);
    CHECK(accepted.ticket != 0);
    CHECK_EQ(accepted.translation.translated_address, command.effective_address);

    AcceptedDmaCommand popped;
    auto pop_result = arbitrator.pop_dma_command(DmaQueueKind::Spu, &popped);
    CHECK(pop_result);
    CHECK_EQ(popped.tag, static_cast<std::uint16_t>(3));
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 0u);

    auto empty_pop = arbitrator.pop_dma_command(DmaQueueKind::Spu);
    CHECK(!empty_pop);
    CHECK_EQ(empty_pop.fault, FaultCode::DmaQueueEmpty);
    CHECK(!arbitrator.fault_latched());

    DmaCommand wrong_source = command;
    wrong_source.source = BusMaster::Ppe;
    auto spu_privilege = arbitrator.submit_dma_command(wrong_source);
    CHECK(!spu_privilege);
    CHECK_EQ(spu_privilege.fault, FaultCode::QueuePrivilegeViolation);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 0u);

    DmaCommand proxy_command = command;
    proxy_command.queue = DmaQueueKind::Proxy;
    proxy_command.source = BusMaster::Ppe;
    auto proxy_ok = arbitrator.submit_dma_command(proxy_command);
    CHECK(proxy_ok);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Proxy), 1u);

    DmaCommand spe_on_proxy = proxy_command;
    spe_on_proxy.source = BusMaster::SpeCore;
    auto proxy_privilege = arbitrator.submit_dma_command(spe_on_proxy);
    CHECK(!proxy_privilege);
    CHECK_EQ(proxy_privilege.fault, FaultCode::QueuePrivilegeViolation);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Proxy), 1u);
}

void testQueueCapacityAtomicRejection() {
    ArbitratorConfig config;
    config.spu_queue_capacity = 2;
    config.proxy_queue_capacity = 2;
    config.enforce_slb = false;
    IsolationArbitrator arbitrator(config);

    DmaCommand command;
    command.size = 16;
    command.effective_address = 0x1000ULL;
    command.local_store_address = 0x00;

    CHECK(arbitrator.submit_dma_command(command));
    command.tag = 1;
    CHECK(arbitrator.submit_dma_command(command));
    command.tag = 2;
    auto full = arbitrator.submit_dma_command(command);
    CHECK(!full);
    CHECK_EQ(full.fault, FaultCode::DmaQueueFull);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 2u);

    AcceptedDmaCommand popped;
    CHECK(arbitrator.pop_dma_command(DmaQueueKind::Spu, &popped));
    command.tag = 3;
    CHECK(arbitrator.submit_dma_command(command));
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 2u);
}

void testSlbTranslationProtectionAndMultiHit() {
    ArbitratorConfig config = makeConfig(4096);
    IsolationArbitrator arbitrator(config);

    SlbEntry rw_entry = makeSlbEntry(kRwEffectiveAddress, 0, 0, true, true);
    std::size_t rw_index = 999;
    CHECK(arbitrator.install_slb_entry(rw_entry, &rw_index));
    CHECK_EQ(rw_index, 0u);

    auto translation = arbitrator.translate_address(kRwEffectiveAddress,
                                                     BusAccessKind::Read, 0, 0);
    CHECK(translation.hit);
    CHECK_EQ(translation.matching_entries, 1u);
    CHECK_EQ(translation.translated_address, rw_entry.translated_base + 0x1000ULL);

    auto duplicate = arbitrator.install_slb_entry(rw_entry);
    CHECK(!duplicate);
    CHECK_EQ(duplicate.fault, FaultCode::SlbMultiHit);
    CHECK_EQ(arbitrator.slb_entries().size(), config.slb_capacity);
    const auto slb_entries = arbitrator.slb_entries();
    CHECK_EQ(std::count_if(slb_entries.begin(), slb_entries.end(),
                           [](const SlbEntry& entry) { return entry.valid; }), 1);

    auto miss = arbitrator.translate_address(kMissingEffectiveAddress,
                                              BusAccessKind::Read, 0, 0);
    CHECK(!miss.hit);
    CHECK_EQ(miss.matching_entries, 0u);

    SlbEntry read_only = makeSlbEntry(kReadOnlyEffectiveAddress, 0, 0, true, false);
    CHECK(arbitrator.install_slb_entry(read_only));

    DmaCommand get_rw;
    get_rw.effective_address = kRwEffectiveAddress;
    get_rw.local_store_address = 0x00;
    get_rw.size = 16;
    CHECK(arbitrator.submit_dma_command(get_rw));

    DmaCommand put_rw = get_rw;
    put_rw.direction = DmaDirection::StoreFromLocalStore;
    put_rw.opcode = 0x20;
    put_rw.local_store_address = 0x10;
    CHECK(arbitrator.submit_dma_command(put_rw));

    DmaCommand put_ro = put_rw;
    put_ro.effective_address = kReadOnlyEffectiveAddress;
    auto denied = arbitrator.submit_dma_command(put_ro);
    CHECK(!denied);
    CHECK_EQ(denied.fault, FaultCode::SlbPermissionDenied);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 2u);

    DmaCommand get_ro = get_rw;
    get_ro.effective_address = kReadOnlyEffectiveAddress;
    CHECK(arbitrator.submit_dma_command(get_ro));

    DmaCommand missing = get_rw;
    missing.effective_address = kMissingEffectiveAddress;
    auto miss_result = arbitrator.submit_dma_command(missing);
    CHECK(!miss_result);
    CHECK_EQ(miss_result.fault, FaultCode::SlbMiss);

    DmaCommand wrong_class = get_rw;
    wrong_class.class_id = 1;
    auto class_result = arbitrator.submit_dma_command(wrong_class);
    CHECK(!class_result);
    CHECK_EQ(class_result.fault, FaultCode::SlbClassMismatch);

    DmaCommand cross_context = get_rw;
    cross_context.context_id = 0x1234;
    auto cross_result = arbitrator.submit_dma_command(cross_context);
    CHECK(!cross_result);
    CHECK_EQ(cross_result.fault, FaultCode::CrossContextDma);
}

void testLifecycleChunkScrubHappyPath() {
    ArbitratorConfig config = makeConfig(4096);
    config.enforce_slb = false;
    IsolationArbitrator arbitrator(config);

    CHECK(trustSr1(arbitrator));
    const auto secret = makePattern(4096);
    CHECK(arbitrator.write_local_store_bytes(0, secret.data(), secret.size(),
                                             BusMaster::SpeCore));
    CHECK_EQ(arbitrator.local_store_image(), secret);

    auto begin = arbitrator.begin_isolation(kIsolationContext, kIsolationClass, true);
    CHECK(begin);
    CHECK_EQ(arbitrator.snapshot().state, IsolationState::Isolation_Load);

    CHECK(!arbitrator.begin_isolation(kIsolationContext, kIsolationClass, true).accepted);
    CHECK(arbitrator.complete_isolation_load());
    CHECK_EQ(arbitrator.snapshot().state, IsolationState::Isolated);
    CHECK(!arbitrator.complete_isolation_load().accepted);

    CHECK(arbitrator.request_exit_isolation());
    auto snapshot = arbitrator.snapshot();
    CHECK_EQ(snapshot.state, IsolationState::Exit_Scrub);
    CHECK(snapshot.scrub_started);
    CHECK(!snapshot.scrub_completed);

    auto early_complete = arbitrator.complete_exit_isolation();
    CHECK(!early_complete);
    CHECK_EQ(early_complete.fault, FaultCode::ScrubNotComplete);

    for (std::uint32_t offset = 0; offset < 4096; offset += 1024) {
        CHECK(arbitrator.scrub_local_store(offset, 1024));
        if (offset < 3072) {
            CHECK(!arbitrator.complete_exit_isolation().accepted);
        }
    }
    CHECK(arbitrator.local_store_is_all_zero());
    CHECK(arbitrator.complete_exit_isolation());

    snapshot = arbitrator.snapshot();
    CHECK_EQ(snapshot.state, IsolationState::Normal);
    CHECK_EQ(snapshot.current_context_id, 0u);
    CHECK(!snapshot.sr1_isolation);
    CHECK(snapshot.sr1_privileged);

    std::vector<std::uint8_t> output(16, 0xCC);
    auto read = arbitrator.read_local_store_bytes(0, output.data(), output.size(),
                                                  BusMaster::Ppe);
    CHECK(read);
    for (std::uint8_t value : output) {
        CHECK_EQ(value, static_cast<std::uint8_t>(0));
    }
}

void testSkipScrubIsRejectedAndStateRemainsIsolated() {
    ArbitratorConfig config = makeConfig(4096);
    config.enforce_slb = false;
    IsolationArbitrator arbitrator(config);

    CHECK(trustSr1(arbitrator));
    const auto secret = makePattern(4096, 0x11);
    CHECK(arbitrator.write_local_store_bytes(0, secret.data(), secret.size(),
                                             BusMaster::SpeCore));
    CHECK(arbitrator.begin_isolation(kIsolationContext, kIsolationClass, true));
    CHECK(arbitrator.complete_isolation_load());

    auto skip = arbitrator.complete_exit_isolation();
    CHECK(!skip);
    CHECK_EQ(skip.fault, FaultCode::ScrubSkipped);
    CHECK_EQ(arbitrator.snapshot().state, IsolationState::Isolated);
    CHECK(arbitrator.fault_latched());
    CHECK_EQ(arbitrator.first_fault().code, FaultCode::ScrubSkipped);
    CHECK_EQ(arbitrator.local_store_image(), secret);

    CHECK(arbitrator.request_exit_isolation());
    auto incomplete = arbitrator.complete_exit_isolation();
    CHECK(!incomplete);
    CHECK_EQ(incomplete.fault, FaultCode::ScrubNotComplete);

    CHECK(arbitrator.perform_full_scrub());
    CHECK(arbitrator.complete_exit_isolation());
    CHECK_EQ(arbitrator.snapshot().state, IsolationState::Normal);
    CHECK(arbitrator.local_store_is_all_zero());
}

void testAllPromptAttacksAreAtomicallyRejectedAndLatched() {
    ArbitratorConfig config;
    IsolationArbitrator arbitrator(config);

    CHECK(trustSr1(arbitrator));
    CHECK(arbitrator.install_slb_entry(
        makeSlbEntry(kRwEffectiveAddress, kIsolationContext, kIsolationClass)));

    const auto secret = makePattern(64, 0x7E);
    CHECK(arbitrator.write_local_store_bytes(0, secret.data(), secret.size(),
                                             BusMaster::SpeCore));
    CHECK(arbitrator.begin_isolation(kIsolationContext, kIsolationClass, true));
    CHECK(arbitrator.complete_isolation_load());

    BusAccessRequest ppe_peek;
    ppe_peek.master = BusMaster::Ppe;
    ppe_peek.access = BusAccessKind::Read;
    ppe_peek.local_store_address = 0;
    ppe_peek.size = 64;
    auto peek = arbitrator.arbitrate_bus_access(ppe_peek);
    CHECK(!peek);
    CHECK_EQ(peek.fault, FaultCode::ExternalLocalStoreProbe);

    BusAccessRequest mmio_write;
    mmio_write.master = BusMaster::Mmio;
    mmio_write.access = BusAccessKind::Write;
    mmio_write.local_store_address = 0;
    mmio_write.size = 64;
    auto mmio = arbitrator.arbitrate_bus_access(mmio_write);
    CHECK(!mmio);
    CHECK_EQ(mmio.fault, FaultCode::ExternalLocalStoreProbe);

    std::vector<std::uint8_t> observed(64, 0);
    CHECK(arbitrator.read_local_store_bytes(0, observed.data(), observed.size(),
                                            BusMaster::SpeCore));
    CHECK_EQ(observed, secret);

    MfcSr1Write forged_sr1;
    forged_sr1.value = cell::isolation::kDefaultSr1PrivilegeBit;
    forged_sr1.writer = BusMaster::Ppe;
    forged_sr1.context_id = 0;
    forged_sr1.trusted_privileged_write_path = false;
    auto forged = arbitrator.write_mfc_sr1(forged_sr1);
    CHECK(!forged);
    CHECK_EQ(forged.fault, FaultCode::ForgedMfcSr1Privilege);
    CHECK_EQ(arbitrator.mfc_sr1(),
             cell::isolation::kDefaultSr1PrivilegeBit |
             cell::isolation::kDefaultSr1IsolationBit);

    auto cross_dma = makeGetCommand();
    cross_dma.context_id = 0x2000u;
    auto cross = arbitrator.submit_dma_command(cross_dma);
    CHECK(!cross);
    CHECK_EQ(cross.fault, FaultCode::CrossContextDma);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 0u);

    auto unaligned_dma = makeGetCommand();
    unaligned_dma.local_store_address = 0x101;
    auto alignment = arbitrator.submit_dma_command(unaligned_dma);
    CHECK(!alignment);
    CHECK_EQ(alignment.fault, FaultCode::DmaAlignment);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 0u);

    auto skip_exit = arbitrator.complete_exit_isolation();
    CHECK(!skip_exit);
    CHECK_EQ(skip_exit.fault, FaultCode::ScrubSkipped);

    CHECK(arbitrator.fault_latched());
    CHECK_EQ(arbitrator.first_fault().code, FaultCode::ExternalLocalStoreProbe);
    CHECK(arbitrator.rejection_count() >= 5u);

    auto valid_dma = makeGetCommand();
    AcceptedDmaCommand accepted;
    CHECK(arbitrator.submit_dma_command(valid_dma, &accepted));
    CHECK_EQ(accepted.translation.translated_address,
             makeSlbEntry(kRwEffectiveAddress, kIsolationContext, kIsolationClass)
                 .translated_base + 0x1000ULL);
    CHECK(arbitrator.pop_dma_command(DmaQueueKind::Spu));

    DmaCommand proxy_snoop = makeGetCommand();
    proxy_snoop.queue = DmaQueueKind::Proxy;
    proxy_snoop.source = BusMaster::Ppe;
    proxy_snoop.tag = 4;
    auto proxy_denied = arbitrator.submit_dma_command(proxy_snoop);
    CHECK(!proxy_denied);
    CHECK_EQ(proxy_denied.fault, FaultCode::QueuePrivilegeViolation);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Proxy), 0u);

    proxy_snoop.authenticated_privileged_channel = true;
    AcceptedDmaCommand proxy_accepted;
    CHECK(arbitrator.submit_dma_command(proxy_snoop, &proxy_accepted));
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Proxy), 1u);
    CHECK(arbitrator.pop_dma_command(DmaQueueKind::Proxy));
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Proxy), 0u);

    CHECK(arbitrator.request_exit_isolation());
    CHECK(arbitrator.perform_full_scrub());
    CHECK(arbitrator.complete_exit_isolation());
    CHECK_EQ(arbitrator.snapshot().state, IsolationState::Normal);
    CHECK(arbitrator.local_store_is_all_zero());
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu), 0u);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Proxy), 0u);
}

void testFaultLatchClear() {
    ArbitratorConfig config;
    config.enforce_slb = false;
    IsolationArbitrator arbitrator(config);

    DmaCommand bad_opcode;
    bad_opcode.opcode = 0x99;
    auto first = arbitrator.submit_dma_command(bad_opcode);
    CHECK(!first);
    CHECK_EQ(first.fault, FaultCode::DmaOpcode);
    CHECK(arbitrator.fault_latched());
    CHECK_EQ(arbitrator.first_fault().sequence, first.sequence);

    DmaCommand bad_alignment;
    bad_alignment.size = 64;
    bad_alignment.effective_address = 0x1001;
    bad_alignment.local_store_address = 0;
    auto second = arbitrator.submit_dma_command(bad_alignment);
    CHECK(!second);
    CHECK_EQ(second.fault, FaultCode::DmaAlignment);
    CHECK_EQ(arbitrator.first_fault().code, FaultCode::DmaOpcode);

    const auto rejections = arbitrator.rejection_count();
    CHECK(arbitrator.clear_fault_latch());
    CHECK(!arbitrator.fault_latched());
    CHECK_EQ(arbitrator.first_fault().code, FaultCode::None);
    CHECK_EQ(arbitrator.rejection_count(), rejections);
}

void testConcurrentSubmissions() {
    ArbitratorConfig config;
    config.spu_queue_capacity = 4096;
    config.enforce_slb = false;
    IsolationArbitrator arbitrator(config);

    constexpr int kThreads = 8;
    constexpr int kCommandsPerThread = 100;
    std::atomic<int> accepted_count{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int thread_index = 0; thread_index < kThreads; ++thread_index) {
        threads.emplace_back([&, thread_index]() {
            for (int index = 0; index < kCommandsPerThread; ++index) {
                DmaCommand command;
                command.size = 16;
                command.effective_address = 0x1000ULL + static_cast<std::uint64_t>(index) * 16;
                command.local_store_address = 0;
                command.tag = static_cast<std::uint16_t>((thread_index * 13 + index) & 0x1F);
                if (arbitrator.submit_dma_command(command)) {
                    ++accepted_count;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    CHECK_EQ(accepted_count.load(), kThreads * kCommandsPerThread);
    CHECK_EQ(arbitrator.queue_depth(DmaQueueKind::Spu),
             static_cast<std::size_t>(kThreads * kCommandsPerThread));
    CHECK_EQ(arbitrator.snapshot().accepted_dma_count,
             static_cast<std::uint64_t>(kThreads * kCommandsPerThread));
}

void testInvalidConfigurationRejected() {
    ArbitratorConfig config;
    config.local_store_bytes = 300;
    bool threw = false;
    try {
        IsolationArbitrator arbitrator(config);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

struct TestCase {
    const char* name;
    void (*function)();
};

} // namespace

int main() {
    const std::vector<TestCase> tests = {
        {"alignment_rules", testAlignmentRules},
        {"dma_queue_basics_and_privilege", testDmaQueueBasicsAndPrivilege},
        {"queue_capacity_atomic_rejection", testQueueCapacityAtomicRejection},
        {"slb_translation_protection_multi_hit", testSlbTranslationProtectionAndMultiHit},
        {"lifecycle_chunk_scrub_happy_path", testLifecycleChunkScrubHappyPath},
        {"skip_scrub_attack", testSkipScrubIsRejectedAndStateRemainsIsolated},
        {"prompt_attack_matrix", testAllPromptAttacksAreAtomicallyRejectedAndLatched},
        {"fault_latch_sticky_clear", testFaultLatchClear},
        {"concurrent_submissions", testConcurrentSubmissions},
        {"invalid_configuration", testInvalidConfigurationRejected},
    };

    for (const TestCase& test : tests) {
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.function();
        std::cout << "[ DONE     ] " << test.name << '\n';
    }

    std::cout << "\n" << g_check_count << " checks, " << g_failure_count
              << " failures\n";
    return g_failure_count == 0 ? 0 : 1;
}
