#include <cstdint>
#include <vector>

#include "opal_helpers.hpp"

namespace {

std::vector<Byte> makeMbrImage(Byte fill = 0x5A) {
    std::vector<Byte> image(512, fill);
    image[510] = 0x55;
    image[511] = 0xAA;
    return image;
}

} // namespace

OPAL_TEST(control_plane_full_authorized_workflow_over_wire) {
    WireRig rig;
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);
    OPAL_CHECK_EQ(tper, 1u);
    std::uint32_t seq = 0;
    rig.authAdmin(tper, host, seq);

    CommandResponse configure = rig.send(
        tper, host, seq, CommandId::ConfigureRange,
        {Token::tinyUint(1), Token::tinyUint(0x1F), Token::integer(std::uint64_t{1000}),
         Token::integer(std::uint64_t{200}), Token::text("data-a")});
    OPAL_CHECK_EQ(configure.status, OpalError::Ok);

    CommandResponse query = rig.send(tper, host, seq, CommandId::QueryRange,
                                      {Token::tinyUint(1)});
    OPAL_CHECK_EQ(query.status, OpalError::Ok);
    OPAL_CHECK_EQ(query.results.size(), 5u);
    OPAL_CHECK_EQ(query.results[1].asUint().value(), 0x1Fu);
    OPAL_CHECK_EQ(query.results[2].asUint().value(), 1000u);
    OPAL_CHECK_EQ(query.results[3].asUint().value(), 200u);
    const auto queriedName = query.results[4].asBytes().value();
    OPAL_CHECK(std::string(reinterpret_cast<const char*>(queriedName.data()),
                           queriedName.size()) == "data-a");

    // Factory lock state (flags bit 3/4 set): read access inside range denied.
    CommandResponse accessLocked = rig.send(
        tper, host, seq, CommandId::CheckAccess,
        {Token::integer(std::uint64_t{1050}), Token::tinyUint(1)});
    OPAL_CHECK_EQ(accessLocked.status, OpalError::Ok);
    OPAL_CHECK_EQ(accessLocked.results[0].asUint().value(), 0u);
    OPAL_CHECK_EQ(accessLocked.results[1].asUint().value(), 1u);

    CommandResponse unlock = rig.send(tper, host, seq, CommandId::UnlockRange,
                                        {Token::tinyUint(1), Token::tinyUint(3)});
    OPAL_CHECK_EQ(unlock.status, OpalError::Ok);

    CommandResponse accessOpen = rig.send(
        tper, host, seq, CommandId::CheckAccess,
        {Token::integer(std::uint64_t{1050}), Token::tinyUint(1)});
    OPAL_CHECK_EQ(accessOpen.results[0].asUint().value(), 1u);

    const std::vector<Byte> image = makeMbrImage();
    CommandResponse provision = rig.send(tper, host, seq, CommandId::MbrProvision,
                                           {Token::bytes(image)});
    OPAL_CHECK_EQ(provision.status, OpalError::Ok);
    CommandResponse readShadow = rig.send(tper, host, seq, CommandId::MbrRead, {});
    OPAL_CHECK_EQ(readShadow.status, OpalError::Ok);
    OPAL_CHECK(readShadow.results[0].asBytes().value() == image);
    CommandResponse verify = rig.send(tper, host, seq, CommandId::MbrVerify, {});
    OPAL_CHECK_EQ(verify.status, OpalError::Ok);
    OPAL_CHECK_EQ(verify.results[0].asUint().value(), 0u);

    // Native control-plane API shares the same session and policy engine.
    OPAL_CHECK_OK(rig.plane.configureRange(tper, rig.makeRange(2, 3000, 100, "native")));
    AccessDecision lockedDecision = rig.plane.checkDataAccess(3050, AccessMode::ReadWrite);
    OPAL_CHECK_FALSE(lockedDecision.allowed);
    OPAL_CHECK_EQ(lockedDecision.rangeId, 2u);
    OPAL_CHECK_OK(rig.plane.unlockRange(tper, 2, AccessMode::ReadWrite));
    AccessDecision openDecision = rig.plane.checkDataAccess(3050, AccessMode::ReadWrite);
    OPAL_CHECK_TRUE(openDecision.allowed);

    OPAL_CHECK(!rig.plane.auditLog().empty());
}

OPAL_TEST(control_plane_overlapping_range_attack_is_blocked) {
    WireRig rig;
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);
    std::uint32_t seq = 0;
    rig.authAdmin(tper, host, seq);

    OPAL_CHECK_OK(rig.plane.configureRange(tper, rig.makeRange(1, 1000, 100)));
    OPAL_CHECK_OK(rig.plane.configureRange(tper, rig.makeRange(2, 2000, 100)));

    // Direct native overlap attempt.
    const Status nativeOverlap =
        rig.plane.configureRange(tper, rig.makeRange(3, 1050, 100, "evil"));
    OPAL_CHECK_EQ(nativeOverlap.code(), OpalError::RangeOverlap);

    // Same attack encoded as a forged-but-valid TCG command stream.
    CommandResponse wireOverlap = rig.send(
        tper, host, seq, CommandId::ConfigureRange,
        {Token::tinyUint(3), Token::tinyUint(0x1F), Token::integer(std::uint64_t{1050}),
         Token::integer(std::uint64_t{100}), Token::text("evil")});
    OPAL_CHECK_EQ(wireOverlap.status, OpalError::RangeOverlap);

    // The overlapping range must never enter the policy table.
    OPAL_CHECK_EQ(rig.plane.ranges().all().size(), 3u); // global + r1 + r2
    OPAL_CHECK(rig.plane.ranges().find(3) == nullptr);
    OPAL_CHECK_OK(rig.plane.ranges().validateBoundaries());

    // Adjacent (non-overlapping) boundaries remain allowed.
    OPAL_CHECK_OK(rig.plane.configureRange(tper, rig.makeRange(3, 1100, 100)));
    OPAL_CHECK_OK(rig.plane.ranges().validateBoundaries());
}

OPAL_TEST(control_plane_authentication_and_user_scope) {
    WireRig rig;
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);
    std::uint32_t seq = 0;

    // Unauthenticated session cannot mutate lock state or ranges.
    CommandResponse unauthUnlock = rig.send(tper, host, seq, CommandId::UnlockRange,
                                             {Token::tinyUint(1), Token::tinyUint(3)});
    OPAL_CHECK_EQ(unauthUnlock.status, OpalError::SessionNotAuthenticated);
    CommandResponse unauthConfigure = rig.send(
        tper, host, seq, CommandId::ConfigureRange,
        {Token::tinyUint(1), Token::tinyUint(0x1F), Token::integer(std::uint64_t{1}),
         Token::integer(std::uint64_t{10}), Token::text("x")});
    OPAL_CHECK_EQ(unauthConfigure.status, OpalError::SessionNotAuthenticated);

    rig.authAdmin(tper, host, seq);
    OPAL_CHECK_OK(rig.plane.configureRange(tper, rig.makeRange(1, 1000, 100, "user-one")));
    OPAL_CHECK_OK(rig.plane.configureRange(tper, rig.makeRange(2, 2000, 100, "user-two")));

    // Range user 1 authenticates with the provisioned default PIN.
    const std::uint32_t userHost = rig.nextHostId();
    const std::uint32_t userTper = rig.startSession(userHost);
    std::uint32_t userSeq = 0;
    rig.authUser(userTper, userHost, userSeq, 1);

    CommandResponse ownUnlock = rig.send(userTper, userHost, userSeq, CommandId::UnlockRange,
                                          {Token::tinyUint(1), Token::tinyUint(3)});
    OPAL_CHECK_EQ(ownUnlock.status, OpalError::Ok);

    CommandResponse configureDenied = rig.send(
        userTper, userHost, userSeq, CommandId::ConfigureRange,
        {Token::tinyUint(3), Token::tinyUint(0x1F), Token::integer(std::uint64_t{5000}),
         Token::integer(std::uint64_t{10}), Token::text("takeover")});
    OPAL_CHECK_EQ(configureDenied.status, OpalError::AuthorityDenied);

    CommandResponse otherRange = rig.send(userTper, userHost, userSeq, CommandId::UnlockRange,
                                          {Token::tinyUint(2), Token::tinyUint(3)});
    OPAL_CHECK_EQ(otherRange.status, OpalError::AuthorityDenied);

    CommandResponse mbrDenied = rig.send(userTper, userHost, userSeq,
                                          CommandId::MbrProvision,
                                          {Token::bytes(makeMbrImage())});
    OPAL_CHECK_EQ(mbrDenied.status, OpalError::AuthorityDenied);

    // Wrong credentials are rejected.
    CommandResponse badPassword = rig.send(
        userTper, userHost, userSeq, CommandId::Authenticate,
        {Token::tinyUint(2), Token::tinyUint(1), Token::text("wrong-pin")});
    OPAL_CHECK_EQ(badPassword.status, OpalError::BadCredentials);
}

OPAL_TEST(control_plane_auth_lockout_after_failures) {
    DeviceConfig config;
    config.maxAuthFailures = 3;
    WireRig rig(config);
    rig.plane.setUserCredential(9, "secret-pin");
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);
    std::uint32_t seq = 0;

    for (int attempt = 1; attempt <= 2; ++attempt) {
        CommandResponse response = rig.send(
            tper, host, seq, CommandId::Authenticate,
            {Token::tinyUint(2), Token::tinyUint(9), Token::text("bad")});
        OPAL_CHECK_EQ(response.status, OpalError::BadCredentials);
    }
    CommandResponse third = rig.send(
        tper, host, seq, CommandId::Authenticate,
        {Token::tinyUint(2), Token::tinyUint(9), Token::text("bad")});
    OPAL_CHECK_EQ(third.status, OpalError::AuthLockedOut);

    // Even the correct PIN is refused while locked out.
    CommandResponse correctButLocked = rig.send(
        tper, host, seq, CommandId::Authenticate,
        {Token::tinyUint(2), Token::tinyUint(9), Token::text("secret-pin")});
    OPAL_CHECK_EQ(correctButLocked.status, OpalError::AuthLockedOut);
}

OPAL_TEST(wire_forgery_replay_and_session_attacks) {
    WireRig rig;
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);

    // Mutate the command-id token tag to an unsupported atom tag.
    std::vector<Byte> mutated =
        rig.rawFrame(tper, host, 0, CommandId::QueryRange, {Token::tinyUint(1)});
    OPAL_CHECK_EQ(mutated[52], static_cast<Byte>(CommandId::QueryRange));
    mutated[52] = 0xEE;
    Result<std::vector<Byte>> mutatedOut = rig.plane.processComPacket(ByteView(mutated));
    OPAL_CHECK(!mutatedOut.ok());
    OPAL_CHECK_EQ(mutatedOut.code(), OpalError::InvalidTokenTag);

    // Truncated frame.
    std::vector<Byte> good =
        rig.rawFrame(tper, host, 0, CommandId::QueryRange, {Token::tinyUint(1)});
    std::vector<Byte> truncated(good.begin(), good.end() - 12);
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(truncated)).code(),
                  OpalError::ComPacketLengthMismatch);

    // Inflated ComPacket Length.
    std::vector<Byte> inflated = good;
    beStore32(inflated.data() + 16, 0xFFFFFF00u);
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(inflated)).code(),
                  OpalError::ComPacketLengthMismatch);

    // Unknown session numbers.
    const std::vector<Byte> ghost =
        rig.rawFrame(999, 999, 0, CommandId::QueryRange, {Token::tinyUint(1)});
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(ghost)).code(),
                  OpalError::SessionNotFound);

    // Non-StartSession command on the zero control session.
    const std::vector<Byte> controlAbuse =
        rig.rawFrame(0, 0, 0, CommandId::QueryRange, {Token::tinyUint(1)});
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(controlAbuse)).code(),
                  OpalError::NoControlSessionCommand);

    // Replay of an identical sequence number.
    const std::vector<Byte> replayFrame =
        rig.rawFrame(tper, host, 0, CommandId::QueryRange, {Token::tinyUint(1)});
    OPAL_CHECK(rig.plane.processComPacket(ByteView(replayFrame)).ok());
    Result<std::vector<Byte>> replayAgain =
        rig.plane.processComPacket(ByteView(replayFrame));
    OPAL_CHECK(!replayAgain.ok());
    OPAL_CHECK_EQ(replayAgain.code(), OpalError::SequenceReplay);

    // Sequence gap.
    const std::vector<Byte> gapFrame =
        rig.rawFrame(tper, host, 5, CommandId::QueryRange, {Token::tinyUint(1)});
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(gapFrame)).code(),
                  OpalError::InvalidSequence);

    // Structurally framed but forged token atom with impossible length.
    const std::vector<Byte> forgedTokenStream = {0x8F};
    PacketFields forgedPacket;
    forgedPacket.tperSessionNumber = tper;
    forgedPacket.hostSessionNumber = host;
    forgedPacket.sequenceNumber = 1;
    const std::vector<Byte> forgedFrame =
        buildLayeredComPacket(rig.comId, forgedPacket, ByteView(forgedTokenStream));
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(forgedFrame)).code(),
                  OpalError::TokenDataOutOfBounds);

    // Unsupported ComID is rejected.
    const std::vector<Byte> badComId = buildCommandComPacket(
        0x0004, tper, host, 1,
        buildCommandTokens(CommandId::Ping, {}));
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(badComId)).code(),
                  OpalError::UnsupportedComId);
}

OPAL_TEST(mbr_shadow_wire_tamper_is_fail_closed) {
    WireRig rig;
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);
    std::uint32_t seq = 0;
    rig.authAdmin(tper, host, seq);

    const std::vector<Byte> image = makeMbrImage();
    OPAL_CHECK_OK(rig.plane.provisionMbrShadow(tper, ByteView(image)));

    // Pre-boot/authentication-less view session.
    const std::uint32_t bootHost = rig.nextHostId();
    const std::uint32_t bootTper = rig.startSession(bootHost);
    std::uint32_t bootSeq = 0;
    CommandResponse bootRead = rig.send(bootTper, bootHost, bootSeq, CommandId::MbrRead, {});
    OPAL_CHECK_EQ(bootRead.status, OpalError::Ok);
    OPAL_CHECK(bootRead.results[0].asBytes().value() == image);

    // Offline tampering of the shadow sector.
    rig.plane.mbr().simulateMediaTamper(100, 0xFF);
    OPAL_CHECK_EQ(rig.plane.verifyMbrShadow().code(), OpalError::MbrTampered);

    // The pre-boot view path fails closed instead of serving a corrupt shadow.
    CommandResponse tamperedRead = rig.send(bootTper, bootHost, bootSeq, CommandId::MbrRead, {});
    OPAL_CHECK_EQ(tamperedRead.status, OpalError::MbrTampered);
    CommandResponse verify = rig.send(bootTper, bootHost, bootSeq, CommandId::MbrVerify, {});
    OPAL_CHECK_EQ(verify.status, OpalError::Ok);
    OPAL_CHECK_EQ(verify.results[0].asUint().value(), 1u);

    // Unauthenticated shadow mutation is blocked at the session policy layer.
    CommandResponse unauthPatch = rig.send(
        bootTper, bootHost, bootSeq, CommandId::MbrPatch,
        {Token::integer(std::uint64_t{0}), Token::bytes(std::vector<Byte>{0x01})});
    OPAL_CHECK_EQ(unauthPatch.status, OpalError::MbrUnauthorized);

    // Authenticated admin patch is accepted and re-seals the manifest.
    CommandResponse adminPatch = rig.send(
        tper, host, seq, CommandId::MbrPatch,
        {Token::integer(std::uint64_t{10}), Token::bytes(std::vector<Byte>{0x11})});
    OPAL_CHECK_EQ(adminPatch.status, OpalError::Ok);
    OPAL_CHECK_OK(rig.plane.verifyMbrShadow());
    OPAL_CHECK_EQ(rig.plane.mbr().storage()[10], 0x11);
}

OPAL_TEST(audit_log_records_denied_security_decisions) {
    WireRig rig;
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);
    std::uint32_t seq = 0;

    rig.send(tper, host, seq, CommandId::UnlockRange,
             {Token::tinyUint(1), Token::tinyUint(3)});
    rig.send(tper, host, seq, CommandId::Authenticate,
             {Token::tinyUint(1), Token::tinyUint(0), Token::text("wrong")});
    rig.authAdmin(tper, host, seq);
    OPAL_CHECK_OK(rig.plane.configureRange(tper, rig.makeRange(1, 1000, 100)));
    OPAL_CHECK(rig.plane.configureRange(tper, rig.makeRange(2, 1050, 100)).code() ==
              OpalError::RangeOverlap);

    OPAL_CHECK_OK(rig.plane.provisionMbrShadow(tper, ByteView(makeMbrImage())));
    rig.plane.mbr().simulateMediaTamper(50, 0x01);
    OPAL_CHECK_EQ(rig.plane.verifyMbrShadow().code(), OpalError::MbrTampered);
    CommandResponse tamperedRead = rig.send(tper, host, seq, CommandId::MbrRead, {});
    OPAL_CHECK_EQ(tamperedRead.status, OpalError::MbrTampered);

    const std::vector<AuditEvent>& log = rig.plane.auditLog();
    bool sawUnauth = false;
    bool sawBadCredentials = false;
    bool sawOverlap = false;
    bool sawTamper = false;
    for (const AuditEvent& event : log) {
        if (!event.permitted) {
            OPAL_CHECK_NE(event.code, OpalError::Ok);
        }
        sawUnauth |= event.code == OpalError::SessionNotAuthenticated;
        sawBadCredentials |= event.code == OpalError::BadCredentials;
        sawOverlap |= event.code == OpalError::RangeOverlap;
        sawTamper |= event.code == OpalError::MbrTampered;
    }
    OPAL_CHECK(sawUnauth);
    OPAL_CHECK(sawBadCredentials);
    OPAL_CHECK(sawOverlap);
    OPAL_CHECK(sawTamper);

    OPAL_CHECK(rig.plane.recentAudit(4).size() <= 4u);
}

OPAL_TEST(native_session_lifecycle) {
    ControlPlane plane;
    Result<std::uint32_t> tper = plane.startSession(4242);
    OPAL_CHECK_OK(tper);
    OPAL_CHECK_EQ(tper.value(), 1u);

    OPAL_CHECK_EQ(plane.authenticate(999, Authority::Admin, 0, "opal-admin").code(),
                  OpalError::SessionNotFound);
    OPAL_CHECK_OK(plane.authenticate(tper.value(), Authority::Admin, 0, "opal-admin"));
    OPAL_CHECK_EQ(plane.authenticate(tper.value(), Authority::Admin, 0, "wrong").code(),
                  OpalError::BadCredentials);
    OPAL_CHECK_OK(plane.closeSession(tper.value()));
    OPAL_CHECK_EQ(plane.authenticate(tper.value(), Authority::Admin, 0, "opal-admin").code(),
                  OpalError::SessionNotFound);
}

OPAL_TEST(control_plane_wire_close_session_invalidates_session) {
    WireRig rig;
    const std::uint32_t host = rig.nextHostId();
    const std::uint32_t tper = rig.startSession(host);
    std::uint32_t seq = 0;

    CommandResponse closed = rig.send(tper, host, seq, CommandId::CloseSession, {});
    OPAL_CHECK_EQ(closed.status, OpalError::Ok);

    // The session is gone: subsequent frames with the same numbers are unknown.
    const std::vector<Byte> afterClose =
        rig.rawFrame(tper, host, 0, CommandId::Ping, {});
    OPAL_CHECK_EQ(rig.plane.processComPacket(ByteView(afterClose)).code(),
                  OpalError::SessionNotFound);

    // Starting a fresh session allocates a new device session number.
    const std::uint32_t newHost = rig.nextHostId();
    const std::uint32_t newTper = rig.startSession(newHost);
    OPAL_CHECK_NE(newTper, tper);
}
