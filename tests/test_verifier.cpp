#include "mini_test.hpp"
#include "frame_builder.hpp"

#include "rdma_guard/rdma_guard.hpp"

#include <limits>

using namespace rdma_guard;
using namespace mgtest;

namespace {

struct Harness {
    VerifierConfig config;
    SecurityVerifier verifier;

    const uint32_t qpA = 0x000100;  // RTS, PD 1, full policy mask
    const uint32_t qpB = 0x000200;  // RTS, PD 1
    const uint32_t qpC = 0x000300;  // RTS, no MR binding
    const uint32_t qpInit = 0x000400;  // stuck in INIT
    const uint32_t qpReadOnly = 0x000500;  // QP policy: remote read only

    uint32_t rw_rkey = 0;    // MR 0x10000, 64KiB, R/W/Atomic, bound qpA
    uint32_t ro_rkey = 0;    // MR 0x20000, 4KiB, remote read only, bound qpA
    uint32_t wo_rkey = 0;    // MR 0x30000, 4KiB, remote write only, bound qpB
    uint32_t atom_rkey = 0;  // MR 0x50000, 4KiB, atomic only, bound qpA

    static VerifierConfig testConfig(VerifierConfig cfg) {
        if (cfg.psn_window_slots == kDefaultPsnWindowSlots) {
            cfg.psn_window_slots = 64;  // compact, deterministic test window
        }
        return cfg.normalized();
    }

    explicit Harness(VerifierConfig cfg = VerifierConfig{})
        : config(testConfig(cfg)), verifier(config) {

        CHECK_TRUE(verifier.addQp(QpDescriptor{
            qpA, 1, QpState::Rts, kAccessRemoteAll | kAccessLocalWrite}));
        CHECK_TRUE(verifier.addQp(QpDescriptor{
            qpB, 1, QpState::Rts, kAccessRemoteAll | kAccessLocalWrite}));
        CHECK_TRUE(verifier.addQp(QpDescriptor{
            qpC, 1, QpState::Rts, kAccessRemoteAll | kAccessLocalWrite}));
        CHECK_TRUE(verifier.addQp(QpDescriptor{
            qpInit, 1, QpState::Init, kAccessRemoteAll}));
        CHECK_TRUE(verifier.addQp(QpDescriptor{
            qpReadOnly, 1, QpState::Rts, kAccessRemoteRead}));

        rw_rkey = verifier.registerMemoryRegion(MrDescriptor{
            0x10000, 0x10000, kAccessRemoteAll, 1, 0, 0, "rw-region", {qpA}});
        ro_rkey = verifier.registerMemoryRegion(MrDescriptor{
            0x20000, 0x1000, kAccessRemoteRead, 1, 0, 0, "ro-region", {qpA}});
        wo_rkey = verifier.registerMemoryRegion(MrDescriptor{
            0x30000, 0x1000, kAccessRemoteWrite, 1, 0, 0, "wo-region", {qpB}});
        atom_rkey = verifier.registerMemoryRegion(MrDescriptor{
            0x50000, 0x1000, kAccessRemoteAtomic, 1, 0, 0, "atom-region", {qpA}});

        CHECK_NE(rw_rkey, 0u);
        CHECK_NE(ro_rkey, 0u);
        CHECK_NE(wo_rkey, 0u);
        CHECK_NE(atom_rkey, 0u);

        // The read-only QP policy may also use the read-write MR; the QP mask
        // must still intersect and deny writes.
        CHECK_TRUE(verifier.bindRkeyToQp(rw_rkey, qpReadOnly));
    }
};

Verdict verifyBuilder(Harness& harness, FrameBuilder& builder,
                      FrameFormat format = FrameFormat::RoceV2Udp) {
    std::vector<uint8_t> frame =
        format == FrameFormat::Bth ? builder.buildBth() : builder.buildRoceV2();
    return harness.verifier.verifyFrame(frame.data(), frame.size(), format);
}

FrameBuilder writeOnly(uint32_t qp, uint32_t psn, uint64_t va, uint32_t rkey,
                       uint32_t length, uint8_t opcode = 0x0A) {
    FrameBuilder builder;
    builder.setOpcode(opcode).setQp(qp).setPsn(psn).setReth(va, rkey, length)
        .addPayloadBytes(length > 4096 ? 64 : length);
    return builder;
}

}  // namespace

TEST_CASE("valid RDMA Write Only is allowed with full audit snapshot") {
    Harness harness;
    FrameBuilder builder = writeOnly(harness.qpA, 10, 0x10000,
                                      harness.rw_rkey, 128);
    Verdict verdict = verifyBuilder(harness, builder);

    CHECK_TRUE(verdict.allowed());
    CHECK_EQ(static_cast<int>(verdict.reason), static_cast<int>(Reason::Ok));
    CHECK_EQ(verdict.opcode, 0x0Au);
    CHECK_EQ(verdict.destination_qp, harness.qpA);
    CHECK_EQ(verdict.psn, 10u);
    CHECK_TRUE(verdict.has_reth);
    CHECK_EQ(verdict.virtual_address, 0x10000ull);
    CHECK_EQ(verdict.rkey, harness.rw_rkey);
    CHECK_EQ(verdict.transfer_length, 128u);
    CHECK_EQ(verdict.offset_in_mr, 0ull);
    CHECK_EQ(verdict.required_access, kAccessRemoteWrite);
    CHECK_TRUE((verdict.granted_access & kAccessRemoteWrite) != 0);
    CHECK_TRUE(verdict.describe().find("ALLOW") != std::string::npos);

    Stats stats = harness.verifier.getStats();
    CHECK_EQ(stats.frames_seen, 1u);
    CHECK_EQ(stats.allowed, 1u);
    CHECK_EQ(stats.denied, 0u);
    CHECK_EQ(stats.opcode_counts[0x0A], 1u);
}

TEST_CASE("unknown destination QP is denied") {
    Harness harness;
    FrameBuilder builder = writeOnly(0x999999, 1, 0x10000,
                                     harness.rw_rkey, 64);
    Verdict verdict = verifyBuilder(harness, builder);
    CHECK_TRUE(!verdict.allowed());
    CHECK_EQ(static_cast<int>(verdict.reason),
             static_cast<int>(Reason::UnknownQp));
}

TEST_CASE("QP in INIT state cannot receive requests") {
    Harness harness;
    FrameBuilder builder = writeOnly(harness.qpInit, 1, 0x10000,
                                     harness.rw_rkey, 64);
    Verdict verdict = verifyBuilder(harness, builder);
    CHECK_EQ(static_cast<int>(verdict.reason),
             static_cast<int>(Reason::QpNotReady));

    CHECK_TRUE(harness.verifier.setQpState(harness.qpInit, QpState::Rts));
    FrameBuilder retry = writeOnly(harness.qpInit, 2, 0x10000,
                                   harness.rw_rkey, 64);
    // rw_rkey is not bound to qpInit, so binding is the next expected failure.
    Verdict retry_verdict = verifyBuilder(harness, retry);
    CHECK_EQ(static_cast<int>(retry_verdict.reason),
             static_cast<int>(Reason::RkeyQpNotBound));
}

TEST_CASE("unknown R_Key is denied") {
    Harness harness;
    FrameBuilder builder = writeOnly(harness.qpA, 1, 0x10000, 0xDEADBEEFu, 64);
    Verdict verdict = verifyBuilder(harness, builder);
    CHECK_EQ(static_cast<int>(verdict.reason),
             static_cast<int>(Reason::UnknownRkey));
}

TEST_CASE("cross-QP R_Key reuse is blocked by the binding check") {
    Harness harness;

    // rw_rkey is bound only to qpA; presenting it to qpB/qpC must fail even
    // though the R_Key itself is valid and the range is inside its MR.
    FrameBuilder to_qp_b = writeOnly(harness.qpB, 1, 0x10000,
                                      harness.rw_rkey, 64);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, to_qp_b).reason),
             static_cast<int>(Reason::RkeyQpNotBound));

    FrameBuilder to_qp_c = writeOnly(harness.qpC, 1, 0x10000,
                                      harness.rw_rkey, 64);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, to_qp_c).reason),
             static_cast<int>(Reason::RkeyQpNotBound));

    // wo_rkey is bound only to qpB; using it through qpA is blocked.
    FrameBuilder wrong_key = writeOnly(harness.qpA, 1, 0x30000,
                                        harness.wo_rkey, 32);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, wrong_key).reason),
             static_cast<int>(Reason::RkeyQpNotBound));

    // The legitimate binding still works.
    FrameBuilder legitimate = writeOnly(harness.qpB, 1, 0x30000,
                                         harness.wo_rkey, 32);
    CHECK_TRUE(verifyBuilder(harness, legitimate).allowed());
}

TEST_CASE("unbinding and removing an R_Key revokes access") {
    Harness harness;
    CHECK_TRUE(harness.verifier.unbindRkeyFromQp(harness.rw_rkey, harness.qpA));
    FrameBuilder builder = writeOnly(harness.qpA, 1, 0x10000,
                                      harness.rw_rkey, 64);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, builder).reason),
             static_cast<int>(Reason::RkeyQpNotBound));

    CHECK_TRUE(harness.verifier.bindRkeyToQp(harness.rw_rkey, harness.qpA));
    CHECK_TRUE(verifyBuilder(harness, builder).allowed());

    CHECK_TRUE(harness.verifier.removeMemoryRegion(harness.rw_rkey));
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, builder).reason),
             static_cast<int>(Reason::UnknownRkey));
}

TEST_CASE("MR permission mask controls write and read opcodes") {
    Harness harness;

    // Read-only MR: write denied, read request allowed.
    FrameBuilder write_ro = writeOnly(harness.qpA, 1, 0x20000,
                                       harness.ro_rkey, 64);
    Verdict write_verdict = verifyBuilder(harness, write_ro);
    CHECK_EQ(static_cast<int>(write_verdict.reason),
             static_cast<int>(Reason::PermissionDenied));
    CHECK_EQ(write_verdict.required_access, kAccessRemoteWrite);
    CHECK_TRUE((write_verdict.granted_access & kAccessRemoteWrite) == 0);

    FrameBuilder read_ro;
    read_ro.setOpcode(0x0C).setQp(harness.qpA).setPsn(2)
        .setReth(0x20000, harness.ro_rkey, 64);
    CHECK_TRUE(verifyBuilder(harness, read_ro).allowed());

    // Write-only MR: read request denied, write allowed.
    FrameBuilder read_wo;
    read_wo.setOpcode(0x0C).setQp(harness.qpB).setPsn(1)
        .setReth(0x30000, harness.wo_rkey, 32);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, read_wo).reason),
             static_cast<int>(Reason::PermissionDenied));

    FrameBuilder write_wo = writeOnly(harness.qpB, 2, 0x30000,
                                       harness.wo_rkey, 32);
    CHECK_TRUE(verifyBuilder(harness, write_wo).allowed());

    // Atomic-only MR denies plain writes.
    FrameBuilder write_atom = writeOnly(harness.qpA, 3, 0x50000,
                                         harness.atom_rkey, 8);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, write_atom).reason),
             static_cast<int>(Reason::PermissionDenied));
}

TEST_CASE("QP policy mask intersects the MR access mask") {
    Harness harness;

    // qpReadOnly grants only remote read; rw_rkey grants everything and is
    // explicitly bound to this QP, but the QP mask still blocks writes.
    FrameBuilder write = writeOnly(harness.qpReadOnly, 1, 0x10000,
                                    harness.rw_rkey, 64);
    Verdict verdict = verifyBuilder(harness, write);
    CHECK_EQ(static_cast<int>(verdict.reason),
             static_cast<int>(Reason::PermissionDenied));

    FrameBuilder read;
    read.setOpcode(0x0C).setQp(harness.qpReadOnly).setPsn(2)
        .setReth(0x10000, harness.rw_rkey, 64);
    CHECK_TRUE(verifyBuilder(harness, read).allowed());
}

TEST_CASE("atomic requests require atomic permission and 8-byte alignment") {
    Harness harness;

    FrameBuilder cas_aligned;
    cas_aligned.setOpcode(0x13).setQp(harness.qpA).setPsn(1)
        .setReth(0x50008, harness.atom_rkey, 8);
    CHECK_TRUE(verifyBuilder(harness, cas_aligned).allowed());

    FrameBuilder fa_aligned;
    fa_aligned.setOpcode(0x14).setQp(harness.qpA).setPsn(2)
        .setReth(0x10008, harness.rw_rkey, 8);
    CHECK_TRUE(verifyBuilder(harness, fa_aligned).allowed());

    FrameBuilder cas_unaligned;
    cas_unaligned.setOpcode(0x13).setQp(harness.qpA).setPsn(3)
        .setReth(0x50001, harness.atom_rkey, 8);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, cas_unaligned).reason),
             static_cast<int>(Reason::AtomicAlignmentFault));

    // Atomic opcode against a non-atomic MR fails the permission mask first.
    FrameBuilder cas_ro;
    cas_ro.setOpcode(0x13).setQp(harness.qpA).setPsn(4)
        .setReth(0x20000, harness.ro_rkey, 8);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, cas_ro).reason),
             static_cast<int>(Reason::PermissionDenied));
}

TEST_CASE("virtual address plus length must stay inside the registered MR") {
    Harness harness;

    FrameBuilder exact_end = writeOnly(harness.qpA, 1, 0x1FFC0,
                                        harness.rw_rkey, 0x40);
    CHECK_TRUE(verifyBuilder(harness, exact_end).allowed());

    FrameBuilder past_end = writeOnly(harness.qpA, 2, 0x1FFFE,
                                       harness.rw_rkey, 4);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, past_end).reason),
             static_cast<int>(Reason::RangeOutOfBounds));

    FrameBuilder before_base = writeOnly(harness.qpA, 3, 0x0FFFF,
                                          harness.rw_rkey, 16);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, before_base).reason),
             static_cast<int>(Reason::RangeOutOfBounds));

    FrameBuilder too_long = writeOnly(harness.qpA, 4, 0x10000,
                                       harness.rw_rkey, 0x10001);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, too_long).reason),
             static_cast<int>(Reason::RangeOutOfBounds));

    FrameBuilder overflow = writeOnly(
        harness.qpA, 5, std::numeric_limits<uint64_t>::max(),
        harness.rw_rkey, 16);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, overflow).reason),
             static_cast<int>(Reason::AddressOverflow));

    // The smaller read-only region enforces its own bounds.
    FrameBuilder ro_oob;
    ro_oob.setOpcode(0x0C).setQp(harness.qpA).setPsn(6)
        .setReth(0x20F00, harness.ro_rkey, 0x200);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, ro_oob).reason),
             static_cast<int>(Reason::RangeOutOfBounds));
}

TEST_CASE("PSN replay and sliding-window injection are rejected") {
    Harness harness;

    FrameBuilder first = writeOnly(harness.qpA, 20, 0x10000,
                                    harness.rw_rkey, 64);
    std::vector<uint8_t> frame = first.buildRoceV2();
    Verdict once = harness.verifier.verifyRoceV2(frame.data(), frame.size());
    CHECK_TRUE(once.allowed());
    Verdict twice = harness.verifier.verifyRoceV2(frame.data(), frame.size());
    CHECK_EQ(static_cast<int>(twice.reason),
             static_cast<int>(Reason::PsnDuplicate));

    FrameBuilder future = writeOnly(harness.qpA, 21, 0x10000,
                                     harness.rw_rkey, 64);
    CHECK_TRUE(verifyBuilder(harness, future).allowed());

    FrameBuilder far_ahead = writeOnly(harness.qpA, 1000, 0x10000,
                                        harness.rw_rkey, 64);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, far_ahead).reason),
             static_cast<int>(Reason::PsnOutsideWindow));

    // Advance the in-order frontier past PSN 0..3, then replay PSN 0.
    for (uint32_t psn = 0; psn < 4; ++psn) {
        FrameBuilder ordered = writeOnly(harness.qpB, psn, 0x30000,
                                          harness.wo_rkey, 16);
        CHECK_TRUE(verifyBuilder(harness, ordered).allowed());
    }
    FrameBuilder replay_old = writeOnly(harness.qpB, 0, 0x30000,
                                         harness.wo_rkey, 16);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, replay_old).reason),
             static_cast<int>(Reason::PsnReplay));
}

TEST_CASE("a denied packet does not consume its PSN slot") {
    Harness harness;

    FrameBuilder bad_range = writeOnly(harness.qpA, 7, 0x1FFFF,
                                        harness.rw_rkey, 64);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, bad_range).reason),
             static_cast<int>(Reason::RangeOutOfBounds));

    FrameBuilder good_same_psn = writeOnly(harness.qpA, 7, 0x10000,
                                            harness.rw_rkey, 64);
    CHECK_TRUE(verifyBuilder(harness, good_same_psn).allowed());
}

TEST_CASE("multi-packet RDMA Write chain is correlated and closed") {
    Harness harness;
    CHECK_TRUE(harness.verifier.setQpInitialPsn(harness.qpA, 0));

    FrameBuilder first;
    first.setOpcode(0x06).setQp(harness.qpA).setPsn(0)
        .setReth(0x10000, harness.rw_rkey, 4096)
        .addPayloadBytes(1024);
    CHECK_TRUE(verifyBuilder(harness, first).allowed());
    CHECK_EQ(harness.verifier.activeTransferCount(), 1u);

    FrameBuilder middle;
    middle.setOpcode(0x07).setQp(harness.qpA).setPsn(1).addPayloadBytes(1024);
    CHECK_TRUE(verifyBuilder(harness, middle).allowed());
    CHECK_EQ(harness.verifier.activeTransferCount(), 1u);

    FrameBuilder last;
    last.setOpcode(0x08).setQp(harness.qpA).setPsn(2).addPayloadBytes(2048);
    CHECK_TRUE(verifyBuilder(harness, last).allowed());
    CHECK_EQ(harness.verifier.activeTransferCount(), 0u);

    // A later standalone middle has no verified chain -> injection blocked.
    FrameBuilder stray;
    stray.setOpcode(0x07).setQp(harness.qpA).setPsn(3).addPayloadBytes(64);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, stray).reason),
             static_cast<int>(Reason::ContinuationWithoutTransfer));
}

TEST_CASE("injected continuation without a First packet is blocked") {
    Harness harness;
    FrameBuilder injected;
    injected.setOpcode(0x07).setQp(harness.qpA).setPsn(0).addPayloadBytes(256);
    Verdict verdict = verifyBuilder(harness, injected);
    CHECK_EQ(static_cast<int>(verdict.reason),
             static_cast<int>(Reason::ContinuationWithoutTransfer));
}

TEST_CASE("continuation with a broken PSN chain is blocked") {
    Harness harness;
    FrameBuilder first;
    first.setOpcode(0x06).setQp(harness.qpA).setPsn(10)
        .setReth(0x10000, harness.rw_rkey, 8192).addPayloadBytes(1024);
    CHECK_TRUE(verifyBuilder(harness, first).allowed());

    // The chain expects PSN 11; a middle carrying PSN 12 skips a sequence.
    FrameBuilder gap;
    gap.setOpcode(0x07).setQp(harness.qpA).setPsn(12).addPayloadBytes(1024);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, gap).reason),
             static_cast<int>(Reason::ContinuationWithoutTransfer));
}

TEST_CASE("UDP port and length policies are enforced") {
    Harness harness;

    FrameBuilder wrong_port = writeOnly(harness.qpA, 1, 0x10000,
                                         harness.rw_rkey, 64);
    wrong_port.setUdpPorts(40000, 1234);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, wrong_port).reason),
             static_cast<int>(Reason::UdpPortMismatch));

    // UDP length field claims only the BTH prefix while the buffer is full:
    // parsing succeeds (bounds use the buffer) but the strict length check fails.
    FrameBuilder bad_length = writeOnly(harness.qpA, 2, 0x10000,
                                         harness.rw_rkey, 64);
    bad_length.setUdpLengthOverride(20);
    CHECK_EQ(static_cast<int>(verifyBuilder(harness, bad_length).reason),
             static_cast<int>(Reason::UdpLengthMismatch));

    FrameBuilder truncated = writeOnly(harness.qpA, 3, 0x10000,
                                        harness.rw_rkey, 64);
    std::vector<uint8_t> frame = truncated.buildRoceV2();
    Verdict verdict = harness.verifier.verifyFrame(frame.data(), 10,
                                                   FrameFormat::RoceV2Udp);
    CHECK_EQ(static_cast<int>(verdict.reason),
             static_cast<int>(Reason::PacketTruncated));
}

TEST_CASE("UDP port enforcement can be disabled for raw tunnel tests") {
    VerifierConfig config;
    config.enforce_udp_port = false;
    config.psn_window_slots = 64;
    Harness harness(config);

    FrameBuilder odd_port = writeOnly(harness.qpA, 1, 0x10000,
                                       harness.rw_rkey, 64);
    odd_port.setUdpPorts(40000, 9999);
    CHECK_TRUE(verifyBuilder(harness, odd_port).allowed());
}

TEST_CASE("raw BTH entry point skips UDP policy and verifies RETH") {
    Harness harness;
    FrameBuilder builder = writeOnly(harness.qpA, 5, 0x10000,
                                      harness.rw_rkey, 64);
    Verdict verdict = verifyBuilder(harness, builder, FrameFormat::Bth);
    CHECK_TRUE(verdict.allowed());
}

TEST_CASE("unknown opcodes follow the configurable strict policy") {
    Harness default_harness;
    FrameBuilder unknown;
    unknown.setOpcode(0x7F).setQp(default_harness.qpA).setPsn(1);
    CHECK_TRUE(verifyBuilder(default_harness, unknown).allowed());

    FrameBuilder send_only;
    send_only.setOpcode(0x04).setQp(default_harness.qpA).setPsn(2)
        .addPayloadBytes(32);
    CHECK_TRUE(verifyBuilder(default_harness, send_only).allowed());

    VerifierConfig strict_config;
    strict_config.deny_unknown_opcode = true;
    strict_config.psn_window_slots = 64;
    Harness strict_harness(strict_config);
    FrameBuilder evil;
    evil.setOpcode(0x7F).setQp(strict_harness.qpA).setPsn(1);
    CHECK_EQ(static_cast<int>(verifyBuilder(strict_harness, evil).reason),
             static_cast<int>(Reason::OpcodePolicyDenied));
}

TEST_CASE("stats aggregate every decision and reason") {
    Harness harness;

    FrameBuilder ok = writeOnly(harness.qpA, 1, 0x10000, harness.rw_rkey, 32);
    CHECK_TRUE(verifyBuilder(harness, ok).allowed());

    FrameBuilder bad_qp = writeOnly(0xABCDEF, 1, 0x10000, harness.rw_rkey, 32);
    verifyBuilder(harness, bad_qp);

    FrameBuilder bad_key = writeOnly(harness.qpA, 2, 0x10000, 0x1u, 32);
    verifyBuilder(harness, bad_key);

    FrameBuilder bad_range = writeOnly(harness.qpA, 3, 0x99999,
                                         harness.rw_rkey, 32);
    verifyBuilder(harness, bad_range);

    Stats stats = harness.verifier.getStats();
    CHECK_EQ(stats.frames_seen, 4u);
    CHECK_EQ(stats.allowed, 1u);
    CHECK_EQ(stats.denied, 3u);
    CHECK_EQ(stats.reason_counts[static_cast<size_t>(Reason::UnknownQp)], 1u);
    CHECK_EQ(stats.reason_counts[static_cast<size_t>(Reason::UnknownRkey)], 1u);
    CHECK_EQ(stats.reason_counts[static_cast<size_t>(Reason::RangeOutOfBounds)],
             1u);

    harness.verifier.resetStats();
    CHECK_EQ(harness.verifier.getStats().frames_seen, 0u);
}

TEST_CASE("verifier config clamps an out-of-range PSN window") {
    VerifierConfig config;
    config.psn_window_slots = 1;
    SecurityVerifier verifier(config);
    CHECK_EQ(verifier.config().psn_window_slots, kMinPsnWindowSlots);

    VerifierConfig huge;
    huge.psn_window_slots = 0xFFFFFFFFu;
    SecurityVerifier huge_verifier(huge);
    CHECK_EQ(huge_verifier.config().psn_window_slots, kMaxPsnWindowSlots);
}
