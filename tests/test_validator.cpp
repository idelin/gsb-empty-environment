#include <vector>

#include "tdisp/tdisp_validator.hpp"
#include "test_macros.hpp"

using namespace tdisp;

namespace {

constexpr uint64_t kWindowBase = 0x80000000ULL;
constexpr uint64_t kWindowSize = 0x40000000ULL;  // 1 GiB

TdispValidator makeValidator() {
    return TdispValidator(
        std::vector<AddressWindow>{{kWindowBase, kWindowSize}});
}

TdiId makeTdi(uint8_t index) {
    TdiId id;
    id.segment = 0;
    id.bus = 0x0A;
    id.device = 0;
    id.function = 0;
    id.interfaceIndex = index;
    return id;
}

MmioRange makeRange(uint64_t gpa, uint64_t size) {
    return MmioRange{gpa, size};
}

ConfigDigest makeDigest(uint8_t marker) {
    ConfigDigest digest{};
    digest[0] = marker;
    digest[31] = static_cast<uint8_t>(marker ^ 0xFFu);
    return digest;
}

void testStateMachineEdges() {
    CHECK_TRUE(TdispValidator::isTransitionAllowed(TdiState::Insecure,
                                                   TdiState::Locked));
    CHECK_TRUE(TdispValidator::isTransitionAllowed(TdiState::Locked,
                                                   TdiState::Running));
    CHECK_TRUE(TdispValidator::isTransitionAllowed(TdiState::Running,
                                                   TdiState::Locked));
    CHECK_TRUE(TdispValidator::isTransitionAllowed(TdiState::Locked,
                                                   TdiState::Insecure));
    CHECK_TRUE(TdispValidator::isTransitionAllowed(TdiState::Insecure,
                                                   TdiState::Error));
    CHECK_TRUE(TdispValidator::isTransitionAllowed(TdiState::Error,
                                                   TdiState::Insecure));

    CHECK_FALSE(TdispValidator::isTransitionAllowed(TdiState::Insecure,
                                                    TdiState::Running));
    CHECK_FALSE(TdispValidator::isTransitionAllowed(TdiState::Running,
                                                    TdiState::Insecure));
    CHECK_FALSE(TdispValidator::isTransitionAllowed(TdiState::Error,
                                                    TdiState::Running));
    CHECK_FALSE(TdispValidator::isTransitionAllowed(TdiState::Locked,
                                                    TdiState::Locked));
}

void testMmioShapeValidation() {
    TdispValidator validator = makeValidator();

    CHECK_OK(validator.validateMmioRanges(
        std::vector<MmioRange>{makeRange(kWindowBase, 0x1000),
                               makeRange(kWindowBase + 0x10000, 0x2000)}));

    CHECK_STATUS(validator.validateMmioRanges(
                     std::vector<MmioRange>{makeRange(kWindowBase, 0)}),
                 TdispStatus::MmioRangeEmpty);

    CHECK_STATUS(validator.validateMmioRanges(std::vector<MmioRange>{
                     makeRange(0xFFFFFFFFFFFFF000ULL, 0x2000)}),
                 TdispStatus::MmioRangeOverflow);

    CHECK_STATUS(validator.validateMmioRanges(
                     std::vector<MmioRange>{makeRange(kWindowBase, 0x1234)}),
                 TdispStatus::MmioRangeNotPowerOfTwo);

    CHECK_STATUS(validator.validateMmioRanges(
                     std::vector<MmioRange>{makeRange(kWindowBase + 0x10,
                                                      0x1000)}),
                 TdispStatus::MmioRangeNotAligned);

    CHECK_STATUS(validator.validateMmioRanges(
                     std::vector<MmioRange>{makeRange(0x1000, 0x1000)}),
                 TdispStatus::MmioOutOfBounds);

    CHECK_STATUS(validator.validateMmioRanges(std::vector<MmioRange>{
                     makeRange(kWindowBase, 0x80000000ULL)}),
                 TdispStatus::MmioOutOfBounds);

    CHECK_STATUS(validator.validateMmioRanges(std::vector<MmioRange>{
                     makeRange(kWindowBase, 0x10000),
                     makeRange(kWindowBase + 0x1000, 0x1000)}),
                 TdispStatus::MmioSelfOverlap);

    CHECK_TRUE(TdispValidator::rangesOverlap(makeRange(0x1000, 0x1000),
                                             makeRange(0x1800, 0x1000)));
    CHECK_FALSE(TdispValidator::rangesOverlap(makeRange(0x1000, 0x1000),
                                              makeRange(0x2000, 0x1000)));
}

void testReportValidation() {
    TdispValidator validator = makeValidator();
    TdiContext context;
    context.id = makeTdi(0);
    context.state = TdiState::Insecure;

    InterfaceReport report;
    report.tdi = context.id;
    report.reportSequence = 1;
    report.configDigest = makeDigest(0x11);
    report.mmioRanges = {makeRange(kWindowBase, 0x1000)};
    CHECK_OK(validator.validateReport(context, report));

    InterfaceReport stale = report;
    stale.reportSequence = 0;
    CHECK_STATUS(validator.validateReport(context, stale),
                 TdispStatus::StaleReportSequence);

    InterfaceReport noDigest = report;
    noDigest.reportSequence = 2;
    noDigest.configDigest = ConfigDigest{};
    CHECK_STATUS(validator.validateReport(context, noDigest),
                 TdispStatus::ConfigDigestMissing);

    InterfaceReport badMmio = report;
    badMmio.reportSequence = 2;
    badMmio.mmioRanges = {makeRange(0x0, 0x1000)};
    CHECK_STATUS(validator.validateReport(context, badMmio),
                 TdispStatus::MmioOutOfBounds);

    // Locked TDI: report must match both frozen baselines exactly.
    context.state = TdiState::Locked;
    context.owner = TenantId{42};
    context.configBaseline = makeDigest(0x11);
    context.mmioBaseline = {makeRange(kWindowBase, 0x1000)};
    context.lastReportSequence = 1;
    report.reportSequence = 2;
    CHECK_OK(validator.validateReport(context, report));

    InterfaceReport tamperedConfig = report;
    tamperedConfig.reportSequence = 3;
    tamperedConfig.configDigest = makeDigest(0x22);
    CHECK_STATUS(validator.validateReport(context, tamperedConfig),
                 TdispStatus::ConfigDigestMismatch);

    InterfaceReport tamperedMmio = report;
    tamperedMmio.reportSequence = 3;
    tamperedMmio.mmioRanges = {makeRange(kWindowBase, 0x2000)};
    CHECK_STATUS(validator.validateReport(context, tamperedMmio),
                 TdispStatus::MmioBaselineMismatch);
}

void testLockAndStateChangeValidation() {
    TdispValidator validator = makeValidator();
    TdiContext context;
    context.id = makeTdi(1);

    LockRequest request;
    request.tdi = context.id;
    request.requester = TenantId{7};
    request.expectedConfigDigest = makeDigest(0x33);
    request.baselineMmio = {makeRange(kWindowBase, 0x1000)};
    CHECK_OK(validator.validateLock(context, request));

    LockRequest noTenant = request;
    noTenant.requester = TenantId::none();
    CHECK_STATUS(validator.validateLock(context, noTenant),
                 TdispStatus::InvalidTenant);

    LockRequest noDigest = request;
    noDigest.expectedConfigDigest = ConfigDigest{};
    CHECK_STATUS(validator.validateLock(context, noDigest),
                 TdispStatus::ConfigDigestMissing);

    context.state = TdiState::Locked;
    context.owner = TenantId{7};
    context.configBaseline = makeDigest(0x33);
    context.mmioBaseline = request.baselineMmio;
    CHECK_STATUS(validator.validateLock(context, request),
                 TdispStatus::InvalidStateTransition);

    StateChangeRequest run;
    run.tdi = context.id;
    run.requester = TenantId{7};
    run.targetState = TdiState::Running;
    CHECK_OK(validator.validateStateChange(context, run));

    StateChangeRequest foreigner = run;
    foreigner.requester = TenantId{99};
    CHECK_STATUS(validator.validateStateChange(context, foreigner),
                 TdispStatus::WrongTenant);

    StateChangeRequest withDigest = run;
    withDigest.verifyConfigDigest = true;
    withDigest.observedConfigDigest = makeDigest(0x33);
    CHECK_OK(validator.validateStateChange(context, withDigest));

    StateChangeRequest mutatedDigest = run;
    mutatedDigest.verifyConfigDigest = true;
    mutatedDigest.observedConfigDigest = makeDigest(0x44);
    CHECK_STATUS(validator.validateStateChange(context, mutatedDigest),
                 TdispStatus::ConfigDigestMismatch);

    StateChangeRequest illegal;
    illegal.tdi = context.id;
    illegal.requester = TenantId{7};
    illegal.targetState = TdiState::Insecure;
    CHECK_OK(validator.validateStateChange(context, illegal));

    context.state = TdiState::Error;
    StateChangeRequest errorBlocked = illegal;
    errorBlocked.targetState = TdiState::Locked;
    CHECK_STATUS(validator.validateStateChange(context, errorBlocked),
                 TdispStatus::RejectedInErrorState);
    errorBlocked.targetState = TdiState::Insecure;
    CHECK_OK(validator.validateStateChange(context, errorBlocked));
}

}  // namespace

int main() {
    testStateMachineEdges();
    testMmioShapeValidation();
    testReportValidation();
    testLockAndStateChangeValidation();
    return tdisp_test::finish("validator");
}
