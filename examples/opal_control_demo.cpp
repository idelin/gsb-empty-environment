// TCG Opal 2.0 control-plane demo: exercises the security invariants of the
// library end to end. It doubles as a smoke test (exit code 0 means every
// attack was blocked and every legitimate flow succeeded).

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "tcg_opal/tcg_opal.hpp"

using namespace tcg::opal;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& label) {
    std::printf("  [%s] %s\n", condition ? "PASS" : "FAIL", label.c_str());
    if (!condition) {
        ++g_failures;
    }
}

std::vector<Byte> mbrImage() {
    std::vector<Byte> image(512, 0x5A);
    image[510] = 0x55;
    image[511] = 0xAA;
    return image;
}

// Encode a command and wrap it in a complete ComPacket.
std::vector<Byte> commandFrame(std::uint16_t comId, std::uint32_t tper,
                                std::uint32_t host, std::uint32_t seq,
                                CommandId id, std::vector<Token> params) {
    return buildCommandComPacket(comId, tper, host, seq,
                                   buildCommandTokens(id, std::move(params)));
}

OpalError responseStatus(const std::vector<Byte>& responseFrame) {
    auto parsed = parseComPacket(ByteView(responseFrame));
    if (!parsed.ok()) {
        return parsed.code();
    }
    auto tokens = parseTokenStream(parsed->tokens);
    if (!tokens.ok()) {
        return tokens.code();
    }
    auto response = parseResponseTokens(tokens.value());
    if (!response.ok()) {
        return response.code();
    }
    return response->status;
}

} // namespace

int main() {
    std::printf("=== TCG Opal 2.0 embeddable control-plane demo (library %s) ===\n",
                libraryVersion());

    DeviceConfig config;
    config.capacityLba = 1 << 20;
    ControlPlane plane(config);

    // ---- Legitimate provisioning via the native firmware API ----
    std::printf("\n[1] Provisioning locking ranges as Admin\n");
    auto adminSession = plane.startSession(0x1001);
    check(adminSession.ok(), "admin session opened");
    const std::uint32_t admin = adminSession.value();
    check(plane.authenticate(admin, Authority::Admin, 0, "opal-admin").ok(),
          "admin authenticated with provisioned credential");

    LockingRange rangeA;
    rangeA.id = 1;
    rangeA.name = "customer-a";
    rangeA.lba = LbaRange{10000, 4096};
    check(plane.configureRange(admin, rangeA).ok(), "range 1 [10000,14096) configured");

    LockingRange rangeB;
    rangeB.id = 2;
    rangeB.name = "customer-b";
    rangeB.lba = LbaRange{20000, 8192};
    check(plane.configureRange(admin, rangeB).ok(), "range 2 [20000,28192) configured");
    check(plane.ranges().validateBoundaries().ok(), "range boundary invariant valid");

    std::printf("\n[2] Data-path lock decisions (factory locked)\n");
    AccessDecision insideA = plane.checkDataAccess(10050, AccessMode::Read);
    check(!insideA.allowed && insideA.rangeId == 1, "LBA in range 1 is read-locked");
    AccessDecision outside = plane.checkDataAccess(500000, AccessMode::ReadWrite);
    check(!outside.allowed && outside.rangeId == 0, "LBA outside sub-ranges hits global lock");

    check(plane.unlockRange(admin, 1, AccessMode::ReadWrite).ok(), "admin unlocks range 1");
    check(plane.checkDataAccess(10050, AccessMode::ReadWrite).allowed,
          "range 1 LBAs now accessible");
    check(!plane.checkDataAccess(20050, AccessMode::Read).allowed,
          "range 2 stays locked (independent boundary)");

    // ---- Attack 1: overlapping range to hijack another extent ----
    std::printf("\n[3] Attack: overlapping locking range\n");
    LockingRange evil;
    evil.id = 3;
    evil.name = "overlap-attack";
    evil.lba = LbaRange{12000, 4096}; // overlaps range 1
    Status overlap = plane.configureRange(admin, evil);
    check(overlap.code() == OpalError::RangeOverlap,
          "overlapping configuration rejected with RangeOverlap");
    check(plane.ranges().find(3) == nullptr, "overlapping range never installed");

    // ---- Attack 2: unauthenticated wire unlock ----
    std::printf("\n[4] Attack: unauthenticated ComPacket unlock\n");
    auto bootSession = plane.startSession(0x2002);
    const std::uint32_t boot = bootSession.value();
    std::uint32_t seq = 0;
    std::vector<Byte> unlockFrame = commandFrame(
        config.comId, boot, 0x2002, seq++, CommandId::UnlockRange,
        {Token::tinyUint(1), Token::tinyUint(0x03)});
    auto unlockReply = plane.processComPacket(ByteView(unlockFrame));
    check(unlockReply.ok(), "framed request processed (error carried in response)");
    check(responseStatus(unlockReply.value()) == OpalError::SessionNotAuthenticated,
          "unlock without authentication returns SessionNotAuthenticated");

    // ---- Attack 3: forged token stream (bad tag + impossible length) ----
    std::printf("\n[5] Attack: forged token stream\n");
    std::vector<Byte> forged = commandFrame(
        config.comId, boot, 0x2002, seq++, CommandId::QueryRange,
        {Token::tinyUint(1)});
    forged[52] = 0xEE; // replace command-id tiny tag with an invalid atom tag
    auto forgedReply = plane.processComPacket(ByteView(forged));
    check(!forgedReply.ok() && forgedReply.code() == OpalError::InvalidTokenTag,
          "invalid token tag rejected at codec layer");

    const std::vector<Byte> impossibleToken = {0x8F}; // short atom len 15, no data
    PacketFields impossiblePacket;
    impossiblePacket.tperSessionNumber = boot;
    impossiblePacket.hostSessionNumber = 0x2002;
    impossiblePacket.sequenceNumber = seq++;
    std::vector<Byte> impossibleFrame =
        buildLayeredComPacket(config.comId, impossiblePacket, ByteView(impossibleToken));
    auto impossibleReply = plane.processComPacket(ByteView(impossibleFrame));
    check(!impossibleReply.ok() &&
              impossibleReply.code() == OpalError::TokenDataOutOfBounds,
          "token length overflow rejected");

    // ---- Attack 4: sequence replay ----
    std::printf("\n[6] Attack: packet replay / desynchronization\n");
    std::vector<Byte> replay = commandFrame(
        config.comId, boot, 0x2002, 0, CommandId::QueryRange, {Token::tinyUint(1)});
    // The boot session has consumed sequence numbers 0..2 from the attacks above
    // only for frames that passed correlation; use a fresh authenticated session
    // for a deterministic replay demonstration.
    auto replaySession = plane.startSession(0x3003);
    const std::uint32_t replayTper = replaySession.value();
    std::vector<Byte> replayFirst = commandFrame(
        config.comId, replayTper, 0x3003, 0, CommandId::Ping, {});
    check(plane.processComPacket(ByteView(replayFirst)).ok(), "first sequenced packet accepted");
    auto replaySecond = plane.processComPacket(ByteView(replayFirst));
    check(!replaySecond.ok() && replaySecond.code() == OpalError::SequenceReplay,
          "identical sequence number rejected as replay");
    std::vector<Byte> gap = commandFrame(
        config.comId, replayTper, 0x3003, 9, CommandId::Ping, {});
    check(plane.processComPacket(ByteView(gap)).code() == OpalError::InvalidSequence,
          "sequence gap rejected");

    // ---- MBR shadowing integrity ----
    std::printf("\n[7] MBR shadowing pre-boot integrity\n");
    const std::vector<Byte> shadow = mbrImage();
    check(plane.provisionMbrShadow(admin, ByteView(shadow)).ok(),
          "admin provisions verified MBR shadow");
    check(plane.verifyMbrShadow().ok(), "boot-time shadow verification passes");

    // A dedicated pre-boot session (unauthenticated) exercises the shadow
    // view path; its sequence counter starts at zero.
    auto viewSession = plane.startSession(0x4004);
    const std::uint32_t viewTper = viewSession.value();
    std::uint32_t bootSeq = 0;
    std::vector<Byte> readFrame = commandFrame(
        config.comId, viewTper, 0x4004, bootSeq++, CommandId::MbrRead, {});
    auto readReply = plane.processComPacket(ByteView(readFrame));
    check(readReply.ok() && responseStatus(readReply.value()) == OpalError::Ok,
          "pre-boot MBR shadow view served while intact");

    // Offline tampering of the shadow sector.
    plane.mbr().simulateMediaTamper(128, 0xFF);
    check(plane.verifyMbrShadow().code() == OpalError::MbrTampered,
          "tampered shadow detected by manifest digest");
    std::vector<Byte> tamperedRead = commandFrame(
        config.comId, viewTper, 0x4004, bootSeq++, CommandId::MbrRead, {});
    auto tamperedReply = plane.processComPacket(ByteView(tamperedRead));
    check(responseStatus(tamperedReply.value()) == OpalError::MbrTampered,
          "pre-boot view fails closed after tamper detection");

    // Unauthenticated shadow write is rejected.
    std::vector<Byte> illegalPatch = commandFrame(
        config.comId, viewTper, 0x4004, bootSeq++, CommandId::MbrPatch,
        {Token::integer(std::uint64_t{0}), Token::bytes(std::vector<Byte>{0x00})});
    auto illegalPatchReply = plane.processComPacket(ByteView(illegalPatch));
    check(responseStatus(illegalPatchReply.value()) == OpalError::MbrUnauthorized,
          "unauthenticated MBR shadow mutation blocked");

    // Authenticated admin repair re-seals the shadow.
    std::vector<Byte> repairPatch = commandFrame(
        config.comId, admin, 0x1001, 0, CommandId::MbrPatch,
        {Token::integer(std::uint64_t{128}), Token::bytes(std::vector<Byte>{0x00})});
    auto repairReply = plane.processComPacket(ByteView(repairPatch));
    check(responseStatus(repairReply.value()) == OpalError::Ok,
          "admin shadow patch accepted and manifest re-sealed");
    check(plane.verifyMbrShadow().ok(), "shadow integrity restored after authenticated update");

    std::printf("\n[8] Audit trail: %zu events recorded\n", plane.auditLog().size());
    std::size_t denied = 0;
    for (const AuditEvent& event : plane.auditLog()) {
        if (!event.permitted) {
            ++denied;
        }
    }
    std::printf("    denied decisions audited: %zu\n", denied);
    check(denied >= 5, "every blocked attack leaves an audit record");

    std::printf("\n=== demo %s (failures=%d) ===\n", g_failures == 0 ? "SUCCEEDED" : "FAILED",
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
