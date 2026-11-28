#include "mpls/rsvp_te.hpp"

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace {

using mpls::rsvp::Bandwidth;
using mpls::rsvp::BypassResult;
using mpls::rsvp::ControlEventType;
using mpls::rsvp::DropReason;
using mpls::rsvp::EroHop;
using mpls::rsvp::EstablishResult;
using mpls::rsvp::LspKey;
using mpls::rsvp::LspSnapshot;
using mpls::rsvp::LinkId;
using mpls::rsvp::NodeId;
using mpls::rsvp::PacketSimulator;
using mpls::rsvp::PathMessage;
using mpls::rsvp::PathStyle;
using mpls::rsvp::ProtectionType;
using mpls::rsvp::ResvMessage;
using mpls::rsvp::RsvpTeEngine;
using mpls::rsvp::Session;
using mpls::rsvp::SessionAttribute;
using mpls::rsvp::SimulationStatus;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

Session makeSession(std::uint32_t tunnelId, NodeId ingress, NodeId egress) {
    Session session;
    session.tunnelId = tunnelId;
    session.extendedTunnelId = 0x01020304U;
    session.ingress = ingress;
    session.egress = egress;
    return session;
}

PathMessage makePath(const Session& session, std::uint32_t lspId,
                     Bandwidth bandwidth, std::uint8_t setupPriority,
                     std::uint8_t holdingPriority, PathStyle style) {
    PathMessage path;
    path.session = session;
    path.lspId = lspId;
    path.bandwidth = bandwidth;
    path.attributes.setupPriority = setupPriority;
    path.attributes.holdingPriority = holdingPriority;
    path.attributes.style = style;
    path.refreshPeriodMs = 30000U;
    path.softStateTimeoutMs = 90000U;
    return path;
}

void checkMonotoneAvailability(const mpls::rsvp::RsvpTeEngine& engine,
                               LinkId linkId) {
    const auto snapshot = engine.topology().linkSnapshot(linkId);
    for (std::size_t index = 1U; index < snapshot.available.size(); ++index) {
        CHECK(snapshot.available[index - 1U] >= snapshot.available[index]);
    }
}

void testPriorityAccountingAndPreemption() {
    RsvpTeEngine engine;
    const NodeId a{1U};
    const NodeId b{2U};
    const LinkId ab = engine.topology().addLink(a, b, 100U);

    Session lowOne = makeSession(1001U, a, b);
    Session lowTwo = makeSession(1002U, a, b);
    Session high = makeSession(1003U, a, b);

    EstablishResult result = engine.establish(
        makePath(lowOne, 1U, 60U, 7U, 7U, PathStyle::SharedExplicit));
    CHECK(result.success);
    result = engine.establish(
        makePath(lowTwo, 1U, 30U, 7U, 7U, PathStyle::SharedExplicit));
    CHECK(result.success);

    result = engine.establish(
        makePath(high, 1U, 30U, 2U, 2U, PathStyle::SharedExplicit));
    CHECK(result.success);
    CHECK(result.preemptions.size() == 1U);
    if (result.preemptions.size() == 1U) {
        CHECK(result.preemptions[0].victim.session.tunnelId == 1002U);
        CHECK(result.preemptions[0].resvErr.code ==
              mpls::rsvp::RsvpErrorCode::Preempted);
    }
    CHECK(engine.activeLsps().size() == 2U);
    CHECK(!engine.lsp(LspKey{lowTwo, 1U}).has_value());

    const auto link = engine.topology().linkSnapshot(ab);
    CHECK(link.used == 90U);
    CHECK(link.available[0U] == 100U);
    CHECK(link.available[2U] == 70U);
    CHECK(link.available[7U] == 10U);
    checkMonotoneAvailability(engine, ab);
    CHECK(engine.topology().bandwidthInvariantsHold());

    bool sawPathTear = false;
    bool sawResvErr = false;
    for (const auto& event : engine.events()) {
        sawPathTear =
            sawPathTear ||
            event.type == ControlEventType::PathTearSentDownstream;
        sawResvErr =
            sawResvErr ||
            event.type == ControlEventType::ResvErrSentUpstream;
    }
    CHECK(sawPathTear);
    CHECK(sawResvErr);
    CHECK(engine.consistencyCheck());
}

void testLowestPriorityFirstAndMinimumExcess() {
    {
        RsvpTeEngine engine;
        const NodeId a{1U};
        const NodeId b{2U};
        const LinkId ab = engine.topology().addLink(a, b, 110U);

        const Session low = makeSession(2001U, a, b);
        const Session middle = makeSession(2002U, a, b);
        const Session newcomer = makeSession(2003U, a, b);

        CHECK(engine
                  .establish(makePath(low, 1U, 100U, 7U, 7U,
                                      PathStyle::SharedExplicit))
                  .success);
        CHECK(engine
                  .establish(makePath(middle, 1U, 10U, 6U, 6U,
                                      PathStyle::SharedExplicit))
                  .success);

        const EstablishResult result = engine.establish(
            makePath(newcomer, 1U, 10U, 5U, 5U,
                     PathStyle::SharedExplicit));
        CHECK(result.success);
        CHECK(result.preemptions.size() == 1U);
        if (result.preemptions.size() == 1U) {
            CHECK(result.preemptions[0].victim.session.tunnelId == 2001U);
        }
        CHECK(engine.lsp(LspKey{middle, 1U}).has_value());
        CHECK(!engine.lsp(LspKey{low, 1U}).has_value());
        CHECK(engine.topology().linkSnapshot(ab).used == 20U);
    }

    {
        RsvpTeEngine engine;
        const NodeId a{1U};
        const NodeId b{2U};
        const LinkId ab = engine.topology().addLink(a, b, 100U);

        const Session small = makeSession(2101U, a, b);
        const Session large = makeSession(2102U, a, b);
        const Session newcomer = makeSession(2103U, a, b);

        CHECK(engine
                  .establish(makePath(small, 1U, 25U, 7U, 7U,
                                      PathStyle::SharedExplicit))
                  .success);
        CHECK(engine
                  .establish(makePath(large, 1U, 65U, 7U, 7U,
                                      PathStyle::SharedExplicit))
                  .success);

        const EstablishResult result = engine.establish(
            makePath(newcomer, 1U, 20U, 6U, 6U,
                     PathStyle::SharedExplicit));
        CHECK(result.success);
        CHECK(result.preemptions.size() == 1U);
        if (result.preemptions.size() == 1U) {
            CHECK(result.preemptions[0].victim.session.tunnelId == 2101U);
        }
        CHECK(engine.topology().linkSnapshot(ab).used == 85U);
    }
}

void testSeMakeBeforeBreakAndFfComparison() {
    {
        RsvpTeEngine engine;
        const NodeId a{1U};
        const NodeId b{2U};
        const NodeId c{3U};
        const NodeId d{4U};
        const LinkId ab = engine.topology().addLink(a, b, 100U);
        const LinkId bd = engine.topology().addLink(b, d, 100U);
        static_cast<void>(engine.topology().addLink(b, c, 100U));
        static_cast<void>(engine.topology().addLink(c, d, 100U));

        const Session tunnel = makeSession(3001U, a, d);
        PathMessage oldPath =
            makePath(tunnel, 10U, 60U, 2U, 2U, PathStyle::SharedExplicit);
        CHECK(engine.establish(oldPath).success);

        PathMessage newPath =
            makePath(tunnel, 11U, 60U, 2U, 2U, PathStyle::SharedExplicit);
        newPath.ero = {EroHop::strictLink(ab), EroHop::strictNode(c),
                       EroHop::strictNode(d)};
        const EstablishResult makeBeforeBreak = engine.establish(newPath);
        CHECK(makeBeforeBreak.success);
        CHECK(makeBeforeBreak.path.size() == 3U);
        CHECK(engine.topology().linkSnapshot(ab).used == 60U);

        mpls::rsvp::PathTearMessage tear;
        tear.session = tunnel;
        tear.lspId = 10U;
        const auto removed = engine.tearDownPath(tear);
        CHECK(removed.success);
        CHECK(removed.releasedBandwidth == 60U);
        CHECK(engine.topology().linkSnapshot(ab).used == 60U);
        CHECK(engine.topology().linkSnapshot(bd).used == 0U);
        CHECK(engine.consistencyCheck());
    }

    {
        RsvpTeEngine engine;
        const NodeId a{1U};
        const NodeId b{2U};
        const NodeId c{3U};
        const NodeId d{4U};
        const LinkId ab = engine.topology().addLink(a, b, 200U);
        const LinkId bd = engine.topology().addLink(b, d, 200U);
        static_cast<void>(engine.topology().addLink(b, c, 200U));
        static_cast<void>(engine.topology().addLink(c, d, 200U));

        const Session tunnel = makeSession(3101U, a, d);
        CHECK(engine
                  .establish(makePath(tunnel, 10U, 60U, 2U, 2U,
                                      PathStyle::FixedFilter))
                  .success);
        PathMessage newPath =
            makePath(tunnel, 11U, 60U, 2U, 2U, PathStyle::FixedFilter);
        newPath.ero = {EroHop::strictNode(b), EroHop::strictNode(c),
                       EroHop::strictNode(d)};
        CHECK(engine.establish(newPath).success);
        CHECK(engine.topology().linkSnapshot(ab).used == 120U);

        mpls::rsvp::PathTearMessage tear;
        tear.session = tunnel;
        tear.lspId = 10U;
        const auto removed = engine.tearDownPath(tear);
        CHECK(removed.success);
        CHECK(removed.releasedBandwidth == 120U);
        CHECK(engine.topology().linkSnapshot(ab).used == 60U);
        CHECK(engine.topology().linkSnapshot(bd).used == 0U);
    }

    {
        RsvpTeEngine engine;
        const NodeId a{1U};
        const NodeId b{2U};
        const NodeId d{3U};
        const LinkId ab = engine.topology().addLink(a, b, 200U);
        const LinkId bd = engine.topology().addLink(b, d, 200U);
        const Session tunnel = makeSession(3201U, a, d);
        CHECK(engine
                  .establish(makePath(tunnel, 20U, 80U, 1U, 1U,
                                      PathStyle::SharedExplicit))
                  .success);
        CHECK(engine
                  .establish(makePath(tunnel, 21U, 60U, 1U, 1U,
                                      PathStyle::SharedExplicit))
                  .success);
        CHECK(engine.topology().linkSnapshot(ab).used == 80U);
        mpls::rsvp::PathTearMessage tear;
        tear.session = tunnel;
        tear.lspId = 20U;
        const auto removed = engine.tearDownPath(tear);
        CHECK(removed.success);
        CHECK(removed.releasedBandwidth == 40U);
        CHECK(engine.topology().linkSnapshot(ab).used == 60U);
        CHECK(engine.topology().linkSnapshot(bd).used == 60U);
    }
}

void testSoftStateAndTearDown() {
    RsvpTeEngine engine;
    const NodeId a{1U};
    const NodeId b{2U};
    const LinkId ab = engine.topology().addLink(a, b, 100U);
    const Session tunnel = makeSession(4001U, a, b);

    PathMessage path =
        makePath(tunnel, 1U, 40U, 2U, 2U, PathStyle::SharedExplicit);
    path.refreshPeriodMs = 50U;
    path.softStateTimeoutMs = 100U;
    const EstablishResult established = engine.establish(path);
    CHECK(established.success);
    CHECK(established.resvMessages.size() == 1U);
    CHECK(engine.normalFibEntries(a).size() == 1U);

    engine.advanceTime(50U);
    const auto refreshedPath = engine.refreshPath(path);
    CHECK(refreshedPath.success);
    ResvMessage resv = established.resvMessages.front();
    resv.refreshPeriodMs = 50U;
    resv.softStateTimeoutMs = 100U;
    CHECK(engine.refreshResv(resv).success);

    engine.advanceTime(90U);
    CHECK(engine.lsp(established.lsp).has_value());
    const std::vector<LspKey> expired = engine.advanceTime(20U);
    CHECK(expired.size() == 1U);
    CHECK(!engine.lsp(established.lsp).has_value());
    CHECK(engine.normalFibEntries(a).empty());
    CHECK(engine.normalFibEntries(b).empty());
    CHECK(engine.topology().linkSnapshot(ab).used == 0U);
    CHECK(engine.topology().linkSnapshot(ab).available[7U] == 100U);

    const PathMessage second =
        makePath(tunnel, 2U, 10U, 2U, 2U, PathStyle::SharedExplicit);
    CHECK(engine.establish(second).success);
    mpls::rsvp::ResvTearMessage tear;
    tear.session = tunnel;
    tear.lspId = 2U;
    const auto removed = engine.tearDownResv(tear);
    CHECK(removed.success);
    CHECK(removed.releasedBandwidth == 10U);
    CHECK(engine.topology().linkSnapshot(ab).used == 0U);
    CHECK(engine.consistencyCheck());
}

void testFacilityBypassAndTwoLabelForwarding() {
    RsvpTeEngine engine;
    const NodeId a{1U};
    const NodeId b{2U};
    const NodeId c{3U};
    const NodeId d{4U};
    const NodeId x{5U};

    const LinkId ab = engine.topology().addLink(a, b, 1000U);
    static_cast<void>(engine.topology().addLink(b, a, 1000U));
    const LinkId bc = engine.topology().addLink(b, c, 1000U);
    static_cast<void>(engine.topology().addLink(c, b, 1000U));
    const LinkId cd = engine.topology().addLink(c, d, 1000U);
    static_cast<void>(engine.topology().addLink(d, c, 1000U));
    const LinkId ax = engine.topology().addLink(a, x, 1000U);
    static_cast<void>(engine.topology().addLink(x, a, 1000U));
    const LinkId xc = engine.topology().addLink(x, c, 1000U);
    static_cast<void>(engine.topology().addLink(c, x, 1000U));

    const Session tunnel = makeSession(5001U, a, d);
    PathMessage path =
        makePath(tunnel, 1U, 10U, 1U, 1U, PathStyle::SharedExplicit);
    const EstablishResult established = engine.establish(path);
    CHECK(established.success);
    CHECK(established.path.size() == 3U);

    const BypassResult linkBypass =
        engine.installFacilityBypass(established.lsp, ab,
                                     ProtectionType::Link);
    CHECK(linkBypass.success);
    CHECK(linkBypass.mergePoint == c);
    CHECK(linkBypass.path.size() == 2U);
    CHECK(linkBypass.path[0U] == ax);
    CHECK(linkBypass.path[1U] == xc);
    CHECK(linkBypass.plrStack.size() == 2U);

    const std::optional<LspSnapshot> snapshot =
        engine.lsp(established.lsp);
    CHECK(snapshot.has_value());
    if (snapshot.has_value()) {
        CHECK(snapshot->labels.count(c) == 1U);
        CHECK(snapshot->bypasses.size() == 1U);
        if (linkBypass.plrStack.size() == 2U &&
            snapshot->labels.count(c) == 1U) {
            CHECK(linkBypass.plrStack[1U] == snapshot->labels.at(c));
        }
    }

    const auto normalAtA =
        engine.normalFibEntry(a, snapshot->labels.at(a));
    CHECK(normalAtA.has_value());
    if (normalAtA.has_value()) {
        CHECK(normalAtA->action == mpls::rsvp::FibAction::Swap);
        CHECK(normalAtA->outLink == ab);
        CHECK(normalAtA->outLabel == snapshot->labels.at(b));
    }
    const auto frrBefore = engine.frrEntries(a);
    CHECK(frrBefore.size() == 1U);
    if (frrBefore.size() == 1U) {
        CHECK(frrBefore[0U].outStack.size() == 2U);
        CHECK(frrBefore[0U].outStack[1U] == snapshot->labels.at(c));
    }
    CHECK(engine.normalFibEntries(a).size() == 1U);
    CHECK(engine.bypassFibEntries(a).size() == 1U);
    const auto bypassAtMergePoint = engine.bypassFibEntries(c);
    CHECK(bypassAtMergePoint.size() == 1U);
    if (bypassAtMergePoint.size() == 1U) {
        CHECK(bypassAtMergePoint[0U].action ==
              mpls::rsvp::FibAction::PopOuter);
    }

    {
        PacketSimulator simulator(engine);
        CHECK(simulator.start(established.lsp));
        CHECK(simulator.run());
        CHECK(simulator.status() == SimulationStatus::Delivered);
        CHECK(simulator.currentNode() == d);
    }

    {
        PacketSimulator simulator(engine);
        CHECK(simulator.start(established.lsp));
        simulator.failLink(ab);
        CHECK(simulator.run());
        CHECK(simulator.status() == SimulationStatus::Delivered);
        CHECK(simulator.currentNode() == d);

        bool sawFrr = false;
        for (const auto& traceStep : simulator.trace()) {
            if (traceStep.usedFrr) {
                sawFrr = true;
                CHECK(traceStep.node == a);
                CHECK(traceStep.stackAfter.size() == 2U);
                if (traceStep.stackAfter.size() == 2U) {
                    CHECK(traceStep.stackAfter[0U] ==
                          linkBypass.plrStack[0U]);
                    CHECK(traceStep.stackAfter[1U] ==
                          linkBypass.plrStack[1U]);
                }
            }
        }
        CHECK(sawFrr);
    }

    const BypassResult nodeBypass =
        engine.installNodeProtection(established.lsp, b);
    CHECK(nodeBypass.success);
    CHECK(nodeBypass.mergePoint == c);

    {
        PacketSimulator simulator(engine);
        CHECK(simulator.start(established.lsp));
        simulator.failNode(b);
        CHECK(simulator.run());
        CHECK(simulator.status() == SimulationStatus::Delivered);
        bool sawFrr = false;
        bool traversedProtectedNode = false;
        for (const auto& traceStep : simulator.trace()) {
            sawFrr = sawFrr || traceStep.usedFrr;
            traversedProtectedNode =
                traversedProtectedNode || traceStep.node == b;
        }
        CHECK(sawFrr);
        CHECK(!traversedProtectedNode);
    }

    CHECK(engine.lsp(established.lsp)->bypasses.size() == 2U);
    CHECK(engine.topology().linkSnapshot(ax).used == 20U);
    CHECK(engine.topology().linkSnapshot(xc).used == 20U);

    const auto removed = engine.tearDownPath(
        mpls::rsvp::PathTearMessage{tunnel, 1U});
    CHECK(removed.success);
    CHECK(removed.removedBypasses == 2U);
    CHECK(removed.releasedBandwidth == 70U);
    CHECK(engine.frrEntries(a).empty());
    CHECK(engine.normalFibEntries(a).empty());
    CHECK(engine.normalFibEntries(b).empty());
    CHECK(engine.normalFibEntries(c).empty());
    CHECK(engine.normalFibEntries(d).empty());
    CHECK(engine.topology().linkSnapshot(ab).used == 0U);
    CHECK(engine.topology().linkSnapshot(bc).used == 0U);
    CHECK(engine.topology().linkSnapshot(cd).used == 0U);
    CHECK(engine.topology().linkSnapshot(ax).used == 0U);
    CHECK(engine.topology().linkSnapshot(xc).used == 0U);
    CHECK(engine.consistencyCheck());
}

void testFrrSoftStateCleanup() {
    RsvpTeEngine engine;
    const NodeId a{1U};
    const NodeId b{2U};
    const NodeId c{3U};
    const NodeId x{4U};
    const LinkId ab = engine.topology().addLink(a, b, 100U);
    static_cast<void>(engine.topology().addLink(b, c, 100U));
    static_cast<void>(engine.topology().addLink(a, x, 100U));
    static_cast<void>(engine.topology().addLink(x, c, 100U));

    const Session tunnel = makeSession(6001U, a, c);
    PathMessage path =
        makePath(tunnel, 1U, 20U, 1U, 1U, PathStyle::SharedExplicit);
    path.softStateTimeoutMs = 100U;
    const EstablishResult established = engine.establish(path);
    CHECK(established.success);
    CHECK(engine.installFacilityBypass(established.lsp, ab,
                                       ProtectionType::Link)
              .success);
    CHECK(!engine.frrEntries(a).empty());
    CHECK(engine.topology().linkSnapshot(ab).used == 20U);
    CHECK(engine.topology().linkSnapshot(engine.topology().findLink(a, x)->id())
              .used == 20U);

    const std::vector<LspKey> expired = engine.advanceTime(101U);
    CHECK(expired.size() == 1U);
    CHECK(engine.frrEntries(a).empty());
    CHECK(engine.normalFibEntries(a).empty());
    CHECK(engine.topology().linkSnapshot(ab).used == 0U);
    CHECK(engine.topology().linkSnapshot(engine.topology().findLink(a, x)->id())
              .used == 0U);
    CHECK(engine.consistencyCheck());
}

void testAutomaticFacilityProtection() {
    RsvpTeEngine engine;
    const NodeId a{1U};
    const NodeId b{2U};
    const NodeId c{3U};
    const NodeId x{4U};
    const LinkId ab = engine.topology().addLink(a, b, 100U);
    static_cast<void>(engine.topology().addLink(b, c, 100U));
    const LinkId ax = engine.topology().addLink(a, x, 100U);
    const LinkId xc = engine.topology().addLink(x, c, 100U);

    const Session tunnel = makeSession(6501U, a, c);
    PathMessage path =
        makePath(tunnel, 1U, 10U, 1U, 1U, PathStyle::SharedExplicit);
    path.attributes.localProtectionDesired = true;
    const EstablishResult established = engine.establish(path);
    CHECK(established.success);
    CHECK(established.bypasses.size() == 1U);
    CHECK(!engine.frrEntries(a).empty());

    const std::optional<LspSnapshot> snapshot =
        engine.lsp(established.lsp);
    CHECK(snapshot.has_value());
    if (snapshot.has_value()) {
        CHECK(snapshot->bypasses.size() == 1U);
        if (snapshot->bypasses.size() == 1U) {
            CHECK(snapshot->bypasses[0U].protectedLink == ab);
            CHECK(snapshot->bypasses[0U].mergePoint == c);
            CHECK(snapshot->bypasses[0U].links.size() == 2U);
            CHECK(snapshot->bypasses[0U].links[0U] == ax);
            CHECK(snapshot->bypasses[0U].links[1U] == xc);
            CHECK(snapshot->bypasses[0U].plrStack.size() == 2U);
        }
    }

    const auto removed = engine.tearDownPath(
        mpls::rsvp::PathTearMessage{tunnel, 1U});
    CHECK(removed.success);
    CHECK(removed.releasedBandwidth == 40U);
    CHECK(engine.frrEntries(a).empty());
    CHECK(engine.consistencyCheck());
}

void testInvalidEroAndZeroPriorityBounds() {
    RsvpTeEngine engine;
    const NodeId a{1U};
    const NodeId b{2U};
    static_cast<void>(engine.topology().addLink(a, b, 100U));
    const Session tunnel = makeSession(7001U, a, b);

    PathMessage bad =
        makePath(tunnel, 1U, 10U, 0U, 0U, PathStyle::SharedExplicit);
    bad.ero = {EroHop::strictNode(NodeId{99U})};
    CHECK(engine.establish(bad).error ==
          mpls::rsvp::SetupError::InvalidEro);

    PathMessage badPriority =
        makePath(tunnel, 1U, 10U, 8U, 8U, PathStyle::SharedExplicit);
    CHECK(engine.establish(badPriority).error ==
          mpls::rsvp::SetupError::InvalidPriority);
}

}  // namespace

int main() {
    testPriorityAccountingAndPreemption();
    testLowestPriorityFirstAndMinimumExcess();
    testSeMakeBeforeBreakAndFfComparison();
    testSoftStateAndTearDown();
    testFacilityBypassAndTwoLabelForwarding();
    testFrrSoftStateCleanup();
    testAutomaticFacilityProtection();
    testInvalidEroAndZeroPriorityBounds();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "All RSVP-TE / MPLS FRR tests passed\n";
    return 0;
}
