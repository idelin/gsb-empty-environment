#include "pef/page_ownership_monitor.hpp"

#include <atomic>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace pef;

namespace {

int g_checks = 0;
int g_failures = 0;

constexpr Lpid kLpidA = 1;
constexpr Lpid kLpidB = 2;
constexpr Lpid kLpidC = 3;
constexpr GuestPhysicalAddress kGpa = 0x00010000ULL;
constexpr GuestPhysicalAddress kGpa2 = 0x00020000ULL;
constexpr FrameNumber kFrameA = 100;
constexpr FrameNumber kFrameB = 101;
constexpr FrameNumber kFrameC = 102;
constexpr FrameNumber kOutA = 200;
constexpr FrameNumber kOutA2 = 201;
constexpr FrameNumber kOutB = 202;
constexpr FrameNumber kOutC = 203;

#define CHECK(condition)                                                                      \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(condition)) {                                                                  \
            ++g_failures;                                                                    \
            std::cerr << "CHECK failed: " #condition << " at " << __FILE__ << ':'             \
                      << __LINE__ << '\n';                                                   \
        }                                                                                    \
    } while (0)

#define CHECK_STATUS(expression, expected_code)                                               \
    do {                                                                                     \
        Status check_status_ = (expression);                                                 \
        ++g_checks;                                                                          \
        if (check_status_.code != (expected_code)) {                                         \
            ++g_failures;                                                                    \
            std::cerr << "STATUS mismatch at " << __FILE__ << ':' << __LINE__ << ": got "     \
                      << errorCodeName(check_status_.code) << ", expected "                   \
                      << errorCodeName(expected_code) << " detail="                          \
                      << check_status_.detail << '\n';                                       \
        }                                                                                    \
    } while (0)

#define CHECK_OK(expression) CHECK_STATUS(expression, ErrorCode::Ok)

Digest textDigest(const std::string& text) {
    return sha256String(text);
}

struct AuditLog {
    std::vector<AuditEvent> events;

    void record(const AuditEvent& event) {
        events.push_back(event);
    }

    bool contains(AuditEventType type, ErrorCode code = ErrorCode::Ok) const {
        for (const AuditEvent& event : events) {
            if (event.type == type && event.code == code) {
                return true;
            }
        }
        return false;
    }
};

AuditSink auditSink(AuditLog& log) {
    return [&log](const AuditEvent& event) { log.record(event); };
}

Status addPrivatePage(PageOwnershipMonitor& monitor,
                      Lpid lpid,
                      GuestPhysicalAddress gpa,
                      FrameNumber frame) {
    return monitor.registerPage(
        PageRegistration{lpid, gpa, frame, RegistrationIntent::Private});
}

PageOutRequest makePageOutRequest(Lpid lpid,
                                   GuestPhysicalAddress gpa,
                                   FrameNumber destination_frame,
                                   const Digest& ciphertext_digest) {
    PageOutRequest request;
    request.lpid = lpid;
    request.guest_physical_address = gpa;
    request.destination_frame = destination_frame;
    request.ciphertext_digest = ciphertext_digest;
    return request;
}

PageInRequest makePageInRequest(const PageOutResult& out_result) {
    PageInRequest request;
    request.lpid = out_result.ticket.page.lpid;
    request.guest_physical_address = out_result.ticket.page.guest_physical_address;
    request.source_frame = out_result.ticket.destination_frame;
    request.ticket_id = out_result.ticket.ticket_id;
    request.epoch = out_result.ticket.epoch;
    request.ciphertext_digest = out_result.ticket.ciphertext_digest;
    request.authentication_digest = out_result.ticket.authentication_digest;
    return request;
}

void testSha256KnownVectors() {
    const Digest empty_expected = {{
        0xe3U, 0xb0U, 0xc4U, 0x42U, 0x98U, 0xfcU, 0x1cU, 0x14U,
        0x9aU, 0xfbU, 0xf4U, 0xc8U, 0x99U, 0x6fU, 0xb9U, 0x24U,
        0x27U, 0xaeU, 0x41U, 0xe4U, 0x64U, 0x9bU, 0x93U, 0x4cU,
        0xa4U, 0x95U, 0x99U, 0x1bU, 0x78U, 0x52U, 0xb8U, 0x55U
    }};
    const Digest abc_expected = {{
        0xbaU, 0x78U, 0x16U, 0xbfU, 0x8fU, 0x01U, 0xcfU, 0xeaU,
        0x41U, 0x41U, 0x40U, 0xdeU, 0x5dU, 0xaeU, 0x22U, 0x23U,
        0xb0U, 0x03U, 0x61U, 0xa3U, 0x96U, 0x17U, 0x7aU, 0x9cU,
        0xb4U, 0x10U, 0xffU, 0x61U, 0xf2U, 0x00U, 0x15U, 0xadU
    }};

    CHECK(sha256Bytes(nullptr, 0) == empty_expected);
    CHECK(sha256String("abc") == abc_expected);
    CHECK(sha256String("abc") != sha256String("abd"));
}

void testHypercallConstants() {
    CHECK(hypercall::kUvEsm == 0xF110U);
    CHECK(hypercall::kUvPageIn == 0xF128U);
    CHECK(hypercall::kUvPageOut == 0xF12CU);
    CHECK(hypercall::kUvSharePage == 0xF130U);
    CHECK(hypercall::kUvUnsharePage == 0xF134U);
    CHECK(hypercall::kUvPageInvalidate == 0xF138U);
    CHECK(hypercall::kUvUnshareAllPages == 0xF140U);
}

void testEsmRegistrationTransitions() {
    AuditLog audit;
    PageOwnershipMonitor monitor(nullptr, auditSink(audit));

    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.registerPage(
        PageRegistration{kLpidA, kGpa2, kFrameB, RegistrationIntent::Normal}));

    auto private_page = monitor.page(kLpidA, kGpa);
    auto normal_page = monitor.page(kLpidA, kGpa2);
    CHECK(private_page.has_value());
    CHECK(normal_page.has_value());
    CHECK(private_page->state == PageState::Normal);
    CHECK(private_page->private_registered);
    CHECK(normal_page->state == PageState::Normal);
    CHECK(!normal_page->private_registered);

    CHECK_OK(monitor.enterSecureMode(kLpidA));
    private_page = monitor.page(kLpidA, kGpa);
    normal_page = monitor.page(kLpidA, kGpa2);
    CHECK(private_page->state == PageState::SecurePrivate);
    CHECK(private_page->epoch == 0);
    CHECK(normal_page->state == PageState::Normal);
    CHECK(normal_page->epoch == 0);

    CHECK_STATUS(monitor.enterSecureMode(kLpidA), ErrorCode::SvmAlreadySecure);
    CHECK_STATUS(monitor.enterSecureMode(kLpidB), ErrorCode::SvmNotFound);
    CHECK_STATUS(monitor.registerSvm(kLpidA), ErrorCode::SvmAlreadyExists);
    CHECK_STATUS(monitor.registerPage(
                     PageRegistration{kLpidA, 0x00001000ULL, kFrameC,
                                      RegistrationIntent::Private}),
                 ErrorCode::InvalidArgument);
    CHECK_STATUS(monitor.registerPage(
                     PageRegistration{kLpidB, kGpa, kFrameC,
                                      RegistrationIntent::Private}),
                 ErrorCode::SvmNotFound);
    CHECK_STATUS(addPrivatePage(monitor, kLpidA, kGpa, kFrameA),
                 ErrorCode::PageAlreadyRegistered);

    CHECK(audit.contains(AuditEventType::EsmEntered));
    CHECK(audit.contains(AuditEventType::PrivatePageEncrypted));
    CHECK(monitor.stats().esm_count == 1);
    CHECK(monitor.stats().page_count == 2);
}

void testPageOutInHappyPathAndMonotonicEpoch() {
    PageOwnershipMonitor monitor;
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.enterSecureMode(kLpidA));

    const Digest ciphertext_one = textDigest("encrypted-page-one");
    PageOutResult out_one = monitor.pageOut(
        makePageOutRequest(kLpidA, kGpa, kOutA, ciphertext_one));
    CHECK_OK(out_one.status);
    CHECK(out_one.ticket.ticket_id == 1);
    CHECK(out_one.ticket.epoch == 1);
    CHECK(out_one.ticket.source_frame == kFrameA);
    CHECK(out_one.ticket.destination_frame == kOutA);
    CHECK(out_one.ticket.authentication_digest.front() != 0);
    CHECK(out_one.ticket.authentication_digest.back() != 0);

    auto paged_out = monitor.page(kLpidA, kGpa);
    CHECK(paged_out->state == PageState::PagingOut);
    CHECK(paged_out->outbound.has_value());
    CHECK(paged_out->outbound->ticket_id == out_one.ticket.ticket_id);
    CHECK(monitor.stats().page_out_count == 1);

    PageInRequest in_one = makePageInRequest(out_one);
    PageInResult in_one_result = monitor.pageIn(in_one);
    CHECK_OK(in_one_result.status);
    CHECK(in_one_result.state == PageState::SecurePrivate);
    CHECK(in_one_result.accepted_epoch == 1);

    auto restored = monitor.page(kLpidA, kGpa);
    CHECK(restored->state == PageState::SecurePrivate);
    CHECK(restored->epoch == 1);
    CHECK(restored->last_accepted_epoch == 1);
    CHECK(!restored->outbound.has_value());
    CHECK(monitor.outboundTicket(out_one.ticket.ticket_id)->consumed);

    const Digest ciphertext_two = textDigest("encrypted-page-two");
    PageOutResult out_two = monitor.pageOut(
        makePageOutRequest(kLpidA, kGpa, kOutA2, ciphertext_two));
    CHECK_OK(out_two.status);
    CHECK(out_two.ticket.ticket_id == 2);
    CHECK(out_two.ticket.epoch == 2);

    PageInRequest in_two = makePageInRequest(out_two);
    CHECK_OK(monitor.pageIn(in_two).status);
    CHECK(monitor.page(kLpidA, kGpa)->last_accepted_epoch == 2);
    CHECK(monitor.stats().page_in_count == 2);

    PageOutRequest bad_order =
        makePageOutRequest(kLpidA, kGpa, kOutB, ciphertext_one);
    bad_order.page_order = 12;
    CHECK_STATUS(monitor.pageOut(bad_order).status, ErrorCode::InvalidArgument);
    CHECK(monitor.page(kLpidA, kGpa)->state == PageState::SecurePrivate);
}

void testPageOutStateGuardsAndPinLifecycle() {
    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
        CHECK_OK(monitor.enterSecureMode(kLpidA));
        CHECK_OK(monitor.clearPrivateContent(
            ClearPrivateContentRequest{kLpidA, kLpidA, kGpa, true}));
        CHECK_OK(monitor.sharePage(
            SharePageRequest{kLpidA, kLpidA, kGpa}));

        PageOutResult out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("shared")));
        CHECK_STATUS(out.status, ErrorCode::SharedPage);
        CHECK(monitor.page(kLpidA, kGpa)->state == PageState::Shared);
    }

    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
        CHECK_OK(monitor.enterSecureMode(kLpidA));

        CHECK_OK(monitor.pinPage(kLpidA, kGpa));
        auto pinned = monitor.page(kLpidA, kGpa);
        CHECK(pinned->state == PageState::Pinned);
        CHECK(pinned->pin_count == 1);
        CHECK(pinned->state_before_pin == PageState::SecurePrivate);

        PageOutResult out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("pinned")));
        CHECK_STATUS(out.status, ErrorCode::PinnedPage);

        CHECK_OK(monitor.pinPage(kLpidA, kGpa));
        CHECK(monitor.page(kLpidA, kGpa)->pin_count == 2);
        CHECK_OK(monitor.unpinPage(kLpidA, kGpa));
        CHECK(monitor.page(kLpidA, kGpa)->state == PageState::Pinned);
        CHECK_OK(monitor.unpinPage(kLpidA, kGpa));
        CHECK(monitor.page(kLpidA, kGpa)->state == PageState::SecurePrivate);
        CHECK_STATUS(monitor.unpinPage(kLpidA, kGpa), ErrorCode::NotPinned);

        CHECK_OK(monitor.pageOut(makePageOutRequest(
                                     kLpidA, kGpa, kOutA,
                                     textDigest("unpinned")))
                     .status);
        CHECK_STATUS(monitor.pinPage(kLpidA, kGpa), ErrorCode::PagingOutPage);
    }

    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(monitor.registerPage(
            PageRegistration{kLpidA, kGpa, kFrameA, RegistrationIntent::Normal}));
        PageOutResult out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("normal")));
        CHECK_STATUS(out.status, ErrorCode::NotSecurePrivate);
    }

    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
        CHECK_OK(monitor.enterSecureMode(kLpidA));
        PageInRequest missing_ticket;
        missing_ticket.lpid = kLpidA;
        missing_ticket.guest_physical_address = kGpa;
        missing_ticket.source_frame = kOutA;
        missing_ticket.ticket_id = 999;
        CHECK_STATUS(monitor.pageIn(missing_ticket).status,
                     ErrorCode::TicketNotFound);
    }
}

void testShareAuthorizationAndClearOrder() {
    AuditLog audit;
    PageOwnershipMonitor monitor(nullptr, auditSink(audit));
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.enterSecureMode(kLpidA));

    CHECK_STATUS(monitor.sharePage(SharePageRequest{kLpidB, kLpidA, kGpa}),
                 ErrorCode::NotTargetSvm);
    CHECK(monitor.page(kLpidA, kGpa)->state == PageState::SecurePrivate);
    CHECK(!monitor.page(kLpidA, kGpa)->private_content_cleared);

    CHECK_STATUS(monitor.sharePage(SharePageRequest{kLpidA, kLpidA, kGpa}),
                 ErrorCode::ContentNotCleared);
    CHECK_STATUS(monitor.clearPrivateContent(
                     ClearPrivateContentRequest{kLpidB, kLpidA, kGpa, true}),
                 ErrorCode::NotTargetSvm);
    CHECK_STATUS(monitor.clearPrivateContent(
                     ClearPrivateContentRequest{kLpidA, kLpidA, kGpa, false}),
                 ErrorCode::ClearEvidenceInvalid);
    CHECK_OK(monitor.clearPrivateContent(
        ClearPrivateContentRequest{kLpidA, kLpidA, kGpa, true}));
    CHECK(monitor.page(kLpidA, kGpa)->private_content_cleared);

    CHECK_OK(monitor.sharePage(SharePageRequest{kLpidA, kLpidA, kGpa}));
    CHECK(monitor.page(kLpidA, kGpa)->state == PageState::Shared);
    CHECK_STATUS(monitor.sharePage(SharePageRequest{kLpidA, kLpidA, kGpa}),
                 ErrorCode::StateConflict);
    CHECK_STATUS(monitor.clearPrivateContent(
                     ClearPrivateContentRequest{kLpidA, kLpidA, kGpa, true}),
                 ErrorCode::NotSecurePrivate);
    CHECK(monitor.stats().share_count == 1);
    CHECK(audit.contains(AuditEventType::ShareRequested,
                         ErrorCode::NotTargetSvm));
    CHECK(audit.contains(AuditEventType::PageShared));
}

void testUnshareRequiresHostUnmap() {
    PageOwnershipMonitor monitor;
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.enterSecureMode(kLpidA));
    CHECK_OK(monitor.clearPrivateContent(
        ClearPrivateContentRequest{kLpidA, kLpidA, kGpa, true}));
    CHECK_OK(monitor.sharePage(SharePageRequest{kLpidA, kLpidA, kGpa}));

    HostMappingResult first_map = monitor.mapHostPage(
        HostMapRequest{kLpidA, kGpa, 0, AccessMode::ReadWrite});
    CHECK_OK(first_map.status);
    CHECK(first_map.mapping.mapping_id == 1);
    CHECK(first_map.mapping.frame == kFrameA);
    CHECK(monitor.page(kLpidA, kGpa)->host_mapping_count == 1);

    CHECK_STATUS(monitor.unsharePage(UnsharePageRequest{kLpidA, kGpa}),
                 ErrorCode::HostMappingStillPresent);
    CHECK(monitor.page(kLpidA, kGpa)->state == PageState::Shared);

    HostMappingResult second_map = monitor.mapHostPage(
        HostMapRequest{kLpidA, kGpa, kFrameA, AccessMode::ReadOnly});
    CHECK_OK(second_map.status);
    CHECK(monitor.page(kLpidA, kGpa)->host_mapping_count == 2);

    CHECK_OK(monitor.unmapHostPage(first_map.mapping.mapping_id));
    CHECK(monitor.page(kLpidA, kGpa)->host_mapping_count == 1);
    CHECK_STATUS(monitor.unsharePage(UnsharePageRequest{kLpidA, kGpa}),
                 ErrorCode::HostMappingStillPresent);
    CHECK_OK(monitor.unmapHostPage(second_map.mapping.mapping_id));
    CHECK(monitor.page(kLpidA, kGpa)->host_mapping_count == 0);

    CHECK_OK(monitor.unsharePage(UnsharePageRequest{kLpidA, kGpa}));
    CHECK(monitor.page(kLpidA, kGpa)->state == PageState::SecurePrivate);

    HostMappingResult denied = monitor.mapHostPage(
        HostMapRequest{kLpidA, kGpa, kFrameA, AccessMode::ReadWrite});
    CHECK_STATUS(denied.status, ErrorCode::HostMappingDenied);
    CHECK(denied.mapping.mapping_id == 0);
    CHECK(monitor.stats().host_mapping_denied_count == 1);
    CHECK_STATUS(monitor.unmapHostPage(999), ErrorCode::HostMappingMissing);

    CHECK_OK(monitor.clearPrivateContent(
        ClearPrivateContentRequest{kLpidA, kLpidA, kGpa, true}));
    CHECK_OK(monitor.sharePage(SharePageRequest{kLpidA, kLpidA, kGpa}));
    HostMappingResult bulk_map = monitor.mapHostPage(
        HostMapRequest{kLpidA, kGpa, kFrameA, AccessMode::ReadOnly});
    CHECK_OK(bulk_map.status);
    CHECK_OK(monitor.unmapAllHostPages(kLpidA, kGpa));
    CHECK(monitor.page(kLpidA, kGpa)->host_mapping_count == 0);
    CHECK_OK(monitor.unsharePage(UnsharePageRequest{kLpidA, kGpa}));
}

void testHostMappingAndDoubleMountInterception() {
    AuditLog audit;
    PageOwnershipMonitor monitor(nullptr, auditSink(audit));
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.enterSecureMode(kLpidA));

    HostMappingResult denied_rw = monitor.mapHostPage(
        HostMapRequest{kLpidA, kGpa, kFrameA, AccessMode::ReadWrite});
    CHECK_STATUS(denied_rw.status, ErrorCode::HostMappingDenied);
    CHECK(denied_rw.mapping.mapping_id == 0);

    HostMappingResult denied_ro = monitor.mapHostPage(
        HostMapRequest{kLpidA, kGpa, kFrameA, AccessMode::ReadOnly});
    CHECK_STATUS(denied_ro.status, ErrorCode::HostMappingDenied);

    HostMappingResult unknown_frame = monitor.mapHostPage(
        HostMapRequest{kLpidA, kGpa, 999, AccessMode::ReadOnly});
    CHECK_STATUS(unknown_frame.status, ErrorCode::FrameNotBound);
    CHECK(monitor.page(kLpidA, kGpa)->host_mapping_count == 0);
    CHECK(monitor.stats().host_mapping_denied_count == 2);

    CHECK_OK(monitor.registerSvm(kLpidB));
    CHECK_STATUS(addPrivatePage(monitor, kLpidB, kGpa, kFrameA),
                 ErrorCode::DuplicateHostFrame);
    CHECK(!monitor.page(kLpidB, kGpa).has_value());
    CHECK(monitor.stats().duplicate_frame_count >= 1);

    CHECK_OK(addPrivatePage(monitor, kLpidB, kGpa, kFrameB));
    CHECK_OK(monitor.enterSecureMode(kLpidB));

    PageOutResult out_a = monitor.pageOut(
        makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("frame-a-out")));
    CHECK_OK(out_a.status);

    PageOutResult duplicate_destination = monitor.pageOut(
        makePageOutRequest(kLpidB, kGpa, kOutA, textDigest("frame-b-out")));
    CHECK_STATUS(duplicate_destination.status, ErrorCode::DuplicateHostFrame);
    CHECK(monitor.page(kLpidB, kGpa)->state == PageState::SecurePrivate);

    CHECK(audit.contains(AuditEventType::HostMappingDenied,
                         ErrorCode::HostMappingDenied));
    CHECK(audit.contains(AuditEventType::DuplicateFrameRejected,
                         ErrorCode::DuplicateHostFrame));
}

void testDigestMismatchMarksAnomaly() {
    PageOwnershipMonitor monitor;
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa2, kFrameB));
    CHECK_OK(monitor.enterSecureMode(kLpidA));

    PageOutResult out_a = monitor.pageOut(
        makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("digest-a")));
    CHECK_OK(out_a.status);
    PageInRequest bad_auth = makePageInRequest(out_a);
    bad_auth.authentication_digest[0] ^= 0x01U;
    CHECK_STATUS(monitor.pageIn(bad_auth).status, ErrorCode::DigestMismatch);

    auto quarantined_a = monitor.page(kLpidA, kGpa);
    CHECK(quarantined_a->state == PageState::PagingOut);
    CHECK(quarantined_a->anomaly.has_value());
    CHECK(quarantined_a->anomaly->code == ErrorCode::DigestMismatch);
    CHECK(monitor.stats().anomaly_count == 1);
    CHECK_STATUS(monitor.pageIn(makePageInRequest(out_a)).status,
                 ErrorCode::AnomalyQuarantined);
    CHECK_STATUS(monitor.pageOut(makePageOutRequest(
                                      kLpidA, kGpa, kOutA2,
                                      textDigest("after-quarantine")))
                     .status,
                 ErrorCode::AnomalyQuarantined);

    PageOutResult out_b = monitor.pageOut(
        makePageOutRequest(kLpidA, kGpa2, kOutB, textDigest("digest-b")));
    CHECK_OK(out_b.status);
    PageInRequest bad_cipher_digest = makePageInRequest(out_b);
    bad_cipher_digest.ciphertext_digest[31] ^= 0x80U;
    CHECK_STATUS(monitor.pageIn(bad_cipher_digest).status,
                 ErrorCode::DigestMismatch);
    CHECK(monitor.page(kLpidA, kGpa2)->anomaly->code ==
          ErrorCode::DigestMismatch);
    CHECK(monitor.stats().anomaly_count == 2);
}

void testEpochRollbackMismatchAndReplay() {
    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
        CHECK_OK(monitor.enterSecureMode(kLpidA));

        PageOutResult first_out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("epoch-1")));
        CHECK_OK(first_out.status);
        CHECK_OK(monitor.pageIn(makePageInRequest(first_out)).status);

        PageOutResult second_out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA2, textDigest("epoch-2")));
        CHECK_OK(second_out.status);
        CHECK(second_out.ticket.epoch == 2);

        PageInRequest old_ticket_in = makePageInRequest(first_out);
        CHECK_STATUS(monitor.pageIn(old_ticket_in).status,
                     ErrorCode::EpochRollback);
        CHECK(monitor.page(kLpidA, kGpa)->anomaly->code ==
              ErrorCode::EpochRollback);
    }

    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
        CHECK_OK(monitor.enterSecureMode(kLpidA));
        PageOutResult out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("epoch-zero")));
        PageInRequest rolled_back = makePageInRequest(out);
        rolled_back.epoch = 0;
        CHECK_STATUS(monitor.pageIn(rolled_back).status,
                     ErrorCode::EpochRollback);
        CHECK(monitor.page(kLpidA, kGpa)->anomaly->code ==
              ErrorCode::EpochRollback);
    }

    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
        CHECK_OK(monitor.enterSecureMode(kLpidA));
        PageOutResult out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("epoch-future")));
        PageInRequest future_epoch = makePageInRequest(out);
        future_epoch.epoch = out.ticket.epoch + 1;
        CHECK_STATUS(monitor.pageIn(future_epoch).status,
                     ErrorCode::EpochMismatch);
        CHECK(monitor.page(kLpidA, kGpa)->anomaly->code ==
              ErrorCode::EpochMismatch);
    }

    {
        PageOwnershipMonitor monitor;
        CHECK_OK(monitor.registerSvm(kLpidA));
        CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
        CHECK_OK(monitor.enterSecureMode(kLpidA));
        PageOutResult out = monitor.pageOut(
            makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("replay")));
        PageInRequest in_request = makePageInRequest(out);
        CHECK_OK(monitor.pageIn(in_request).status);
        CHECK_STATUS(monitor.pageIn(in_request).status,
                     ErrorCode::TicketConsumed);
        CHECK(monitor.page(kLpidA, kGpa)->anomaly->code ==
              ErrorCode::TicketConsumed);
    }
}

void testCrossLpidCiphertextReuse() {
    AuditLog audit;
    PageOwnershipMonitor monitor(nullptr, auditSink(audit));
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(monitor.registerSvm(kLpidB));
    CHECK_OK(monitor.registerSvm(kLpidC));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(addPrivatePage(monitor, kLpidB, kGpa, kFrameB));
    CHECK_OK(addPrivatePage(monitor, kLpidC, kGpa, kFrameC));
    CHECK_OK(monitor.enterSecureMode(kLpidA));
    CHECK_OK(monitor.enterSecureMode(kLpidB));
    CHECK_OK(monitor.enterSecureMode(kLpidC));

    const Digest shared_ciphertext = textDigest("old-cross-lpid-ciphertext");
    PageOutResult out_a = monitor.pageOut(
        makePageOutRequest(kLpidA, kGpa, kOutA, shared_ciphertext));
    CHECK_OK(out_a.status);

    PageInRequest malicious_for_b = makePageInRequest(out_a);
    malicious_for_b.lpid = kLpidB;
    malicious_for_b.guest_physical_address = kGpa;
    CHECK_STATUS(monitor.pageIn(malicious_for_b).status,
                 ErrorCode::CrossLpidReuse);
    CHECK(monitor.page(kLpidB, kGpa)->anomaly->code ==
          ErrorCode::CrossLpidReuse);
    CHECK(monitor.page(kLpidB, kGpa)->state == PageState::SecurePrivate);
    CHECK(!monitor.outboundTicket(out_a.ticket.ticket_id)->consumed);

    PageOutResult out_c = monitor.pageOut(
        makePageOutRequest(kLpidC, kGpa, kOutC, textDigest("c-own-ciphertext")));
    CHECK_OK(out_c.status);
    PageInRequest digest_reuse_for_c = makePageInRequest(out_c);
    digest_reuse_for_c.ciphertext_digest = shared_ciphertext;
    digest_reuse_for_c.authentication_digest = out_a.ticket.authentication_digest;
    CHECK_STATUS(monitor.pageIn(digest_reuse_for_c).status,
                 ErrorCode::CrossLpidReuse);
    CHECK(monitor.page(kLpidC, kGpa)->anomaly->code ==
          ErrorCode::CrossLpidReuse);
    CHECK(audit.contains(AuditEventType::SecurityAnomaly,
                         ErrorCode::CrossLpidReuse));
}

void testConcurrentPageOutRace() {
    PageOwnershipMonitor monitor;
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.enterSecureMode(kLpidA));

    constexpr int kThreadCount = 16;
    const PageOutRequest shared_request = makePageOutRequest(
        kLpidA, kGpa, kOutA, textDigest("concurrent-page-out"));
    std::vector<PageOutResult> results(kThreadCount);
    std::vector<std::thread> threads;
    std::atomic<bool> start{false};

    for (int index = 0; index < kThreadCount; ++index) {
        threads.emplace_back([&, index]() {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            results[index] = monitor.pageOut(shared_request);
        });
    }

    start.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }

    int success_count = 0;
    int race_count = 0;
    for (const PageOutResult& result : results) {
        if (result.status.code == ErrorCode::Ok) {
            ++success_count;
            CHECK(result.ticket.epoch == 1);
        } else if (result.status.code == ErrorCode::ConcurrentPageOut) {
            ++race_count;
        } else {
            CHECK(false);
            std::cerr << "Unexpected concurrent page-out code: "
                      << errorCodeName(result.status.code) << '\n';
        }
    }

    CHECK(success_count == 1);
    CHECK(race_count == kThreadCount - 1);
    CHECK(monitor.stats().page_out_count == 1);
    CHECK(monitor.stats().race_count == kThreadCount - 1);
    CHECK(monitor.page(kLpidA, kGpa)->state == PageState::PagingOut);
}

void testConcurrentDistinctPages() {
    PageOwnershipMonitor monitor;
    CHECK_OK(monitor.registerSvm(kLpidA));
    constexpr int kPageCount = 8;
    for (int index = 0; index < kPageCount; ++index) {
        const GuestPhysicalAddress gpa = kGpa * static_cast<GuestPhysicalAddress>(index + 1);
        CHECK_OK(addPrivatePage(monitor, kLpidA, gpa,
                                kFrameA + static_cast<FrameNumber>(index)));
    }
    CHECK_OK(monitor.enterSecureMode(kLpidA));

    std::vector<int> restored(kPageCount, 0);
    std::vector<std::thread> threads;
    for (int index = 0; index < kPageCount; ++index) {
        threads.emplace_back([&, index]() {
            const GuestPhysicalAddress gpa =
                kGpa * static_cast<GuestPhysicalAddress>(index + 1);
            const FrameNumber destination =
                kOutA + static_cast<FrameNumber>(index);
            PageOutRequest out_request = makePageOutRequest(
                kLpidA, gpa, destination,
                textDigest("distinct-concurrent-" + std::to_string(index)));
            PageOutResult out_result = monitor.pageOut(out_request);
            if (!out_result.status.ok()) {
                return;
            }
            PageInResult in_result = monitor.pageIn(makePageInRequest(out_result));
            restored[index] = in_result.status.ok() ? 1 : 0;
        });
    }

    for (std::thread& thread : threads) {
        thread.join();
    }

    for (int index = 0; index < kPageCount; ++index) {
        CHECK(restored[index] != 0);
        const GuestPhysicalAddress gpa =
            kGpa * static_cast<GuestPhysicalAddress>(index + 1);
        CHECK(monitor.page(kLpidA, gpa)->state == PageState::SecurePrivate);
    }
}

Digest customBindingDigest(const PageAuthenticationBinding& binding) {
    Digest digest{};
    digest[0] = static_cast<std::uint8_t>(binding.epoch);
    digest[1] = static_cast<std::uint8_t>(binding.lpid);
    digest[2] = static_cast<std::uint8_t>(binding.destination_frame);
    digest[31] = 0xA5U;
    return digest;
}

void testCustomDigestFunction() {
    PageOwnershipMonitor monitor(customBindingDigest);
    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.enterSecureMode(kLpidA));

    PageOutResult out = monitor.pageOut(
        makePageOutRequest(kLpidA, kGpa, kOutA, textDigest("custom")));
    CHECK_OK(out.status);
    CHECK(out.ticket.authentication_digest[0] == 1);
    CHECK(out.ticket.authentication_digest[1] == kLpidA);
    CHECK(out.ticket.authentication_digest[2] == static_cast<std::uint8_t>(kOutA));
    CHECK(out.ticket.authentication_digest[31] == 0xA5U);

    CHECK_OK(monitor.pageIn(makePageInRequest(out)).status);
}

void testUnknownPagesAndSvmIsolation() {
    PageOwnershipMonitor monitor;
    CHECK(!monitor.page(kLpidA, kGpa).has_value());
    CHECK(monitor.pagesForLpid(kLpidA).empty());
    CHECK_STATUS(monitor.pinPage(kLpidA, kGpa), ErrorCode::PageNotFound);
    CHECK_STATUS(monitor.unpinPage(kLpidA, kGpa), ErrorCode::PageNotFound);
    CHECK_STATUS(monitor.clearPrivateContent(
                     ClearPrivateContentRequest{kLpidA, kLpidA, kGpa, true}),
                 ErrorCode::PageNotFound);
    CHECK_STATUS(monitor.sharePage(SharePageRequest{kLpidA, kLpidA, kGpa}),
                 ErrorCode::PageNotFound);
    CHECK_STATUS(monitor.unsharePage(UnsharePageRequest{kLpidA, kGpa}),
                 ErrorCode::PageNotFound);
    CHECK_STATUS(monitor.unmapHostPage(1), ErrorCode::HostMappingMissing);

    CHECK_OK(monitor.registerSvm(kLpidA));
    CHECK_OK(addPrivatePage(monitor, kLpidA, kGpa, kFrameA));
    CHECK_OK(monitor.enterSecureMode(kLpidA));
    CHECK(!monitor.page(kLpidB, kGpa).has_value());
    CHECK_STATUS(monitor.pageOut(makePageOutRequest(kLpidB, kGpa, kOutA,
                                                    textDigest("wrong-lpid")))
                     .status,
                 ErrorCode::PageNotFound);
    CHECK(monitor.pagesForLpid(kLpidA).size() == 1);
}

} // namespace

int main() {
    testSha256KnownVectors();
    testHypercallConstants();
    testEsmRegistrationTransitions();
    testPageOutInHappyPathAndMonotonicEpoch();
    testPageOutStateGuardsAndPinLifecycle();
    testShareAuthorizationAndClearOrder();
    testUnshareRequiresHostUnmap();
    testHostMappingAndDoubleMountInterception();
    testDigestMismatchMarksAnomaly();
    testEpochRollbackMismatchAndReplay();
    testCrossLpidCiphertextReuse();
    testConcurrentPageOutRace();
    testConcurrentDistinctPages();
    testCustomDigestFunction();
    testUnknownPagesAndSvmIsolation();

    std::cout << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
