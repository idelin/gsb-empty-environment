#include "pef/page_ownership_monitor.hpp"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace pef {

namespace {

std::uint32_t rotateRight32(std::uint32_t value, unsigned amount) noexcept {
    return (value >> amount) | (value << (32U - amount));
}

class Sha256Hasher {
public:
    Sha256Hasher() = default;

    void update(const std::uint8_t* data, std::size_t size) {
        if (data == nullptr || size == 0) {
            return;
        }
        bit_length_ += static_cast<std::uint64_t>(size) * 8U;

        while (size > 0) {
            const std::size_t available = kBlockSize - buffer_length_;
            const std::size_t take = std::min(size, available);
            std::copy(data, data + take, buffer_.begin() + buffer_length_);
            buffer_length_ += take;
            data += take;
            size -= take;

            if (buffer_length_ == kBlockSize) {
                compress(buffer_.data());
                buffer_length_ = 0;
            }
        }
    }

    Digest finalize() {
        const std::uint64_t bit_length = bit_length_;
        buffer_[buffer_length_++] = 0x80U;

        if (buffer_length_ > 56U) {
            while (buffer_length_ < kBlockSize) {
                buffer_[buffer_length_++] = 0;
            }
            compress(buffer_.data());
            buffer_length_ = 0;
        }

        while (buffer_length_ < 56U) {
            buffer_[buffer_length_++] = 0;
        }

        for (unsigned index = 0; index < 8U; ++index) {
            buffer_[56U + index] =
                static_cast<std::uint8_t>(bit_length >> (56U - 8U * index));
        }
        compress(buffer_.data());

        Digest digest{};
        for (unsigned index = 0; index < 8U; ++index) {
            digest[4U * index] = static_cast<std::uint8_t>(state_[index] >> 24U);
            digest[4U * index + 1U] =
                static_cast<std::uint8_t>(state_[index] >> 16U);
            digest[4U * index + 2U] =
                static_cast<std::uint8_t>(state_[index] >> 8U);
            digest[4U * index + 3U] =
                static_cast<std::uint8_t>(state_[index]);
        }
        return digest;
    }

private:
    static constexpr std::size_t kBlockSize = 64;

    static constexpr std::uint32_t kRoundConstants[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
    };

    std::array<std::uint32_t, 8> state_{{
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    }};
    std::array<std::uint8_t, kBlockSize> buffer_{};
    std::size_t buffer_length_ = 0;
    std::uint64_t bit_length_ = 0;

    void compress(const std::uint8_t* block) {
        std::array<std::uint32_t, 64> words{};
        for (unsigned index = 0; index < 16U; ++index) {
            words[index] =
                (static_cast<std::uint32_t>(block[4U * index]) << 24U) |
                (static_cast<std::uint32_t>(block[4U * index + 1U]) << 16U) |
                (static_cast<std::uint32_t>(block[4U * index + 2U]) << 8U) |
                static_cast<std::uint32_t>(block[4U * index + 3U]);
        }

        for (unsigned index = 16U; index < 64U; ++index) {
            const std::uint32_t value = words[index - 15U];
            const std::uint32_t sigma0 =
                rotateRight32(value, 7U) ^ rotateRight32(value, 18U) ^ (value >> 3U);
            const std::uint32_t previous = words[index - 2U];
            const std::uint32_t sigma1 =
                rotateRight32(previous, 17U) ^ rotateRight32(previous, 19U) ^
                (previous >> 10U);
            words[index] = words[index - 16U] + sigma0 + words[index - 7U] + sigma1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (unsigned index = 0; index < 64U; ++index) {
            const std::uint32_t sigma1 =
                rotateRight32(e, 6U) ^ rotateRight32(e, 11U) ^ rotateRight32(e, 25U);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 =
                h + sigma1 + choose + kRoundConstants[index] + words[index];
            const std::uint32_t sigma0 =
                rotateRight32(a, 2U) ^ rotateRight32(a, 13U) ^ rotateRight32(a, 22U);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sigma0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }
};

bool constantTimeEqual(const Digest& left, const Digest& right) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        difference |= static_cast<std::uint8_t>(left[index] ^ right[index]);
    }
    return difference == 0;
}

bool isSixteenKibAligned(GuestPhysicalAddress address) noexcept {
    return (address & (kPageSizeBytes - 1U)) == 0;
}

} // namespace

Digest sha256Bytes(const std::uint8_t* data, std::size_t size) {
    Sha256Hasher hasher;
    hasher.update(data, size);
    return hasher.finalize();
}

Digest sha256String(std::string_view text) {
    return sha256Bytes(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

Digest defaultPageAuthenticationDigest(const PageAuthenticationBinding& binding) {
    constexpr std::string_view domain = "pef-page-ownership-binding-v1";
    std::vector<std::uint8_t> encoded;
    encoded.reserve(domain.size() + 2U + 7U * sizeof(std::uint64_t) +
                    kDigestSize);
    encoded.insert(encoded.end(), domain.begin(), domain.end());

    auto appendUInt16 = [&encoded](std::uint16_t value) {
        encoded.push_back(static_cast<std::uint8_t>(value & 0xFFU));
        encoded.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    };
    auto appendUInt64 = [&encoded](std::uint64_t value) {
        for (unsigned index = 0; index < 8U; ++index) {
            encoded.push_back(
                static_cast<std::uint8_t>((value >> (8U * index)) & 0xFFU));
        }
    };

    appendUInt16(binding.lpid);
    appendUInt64(binding.guest_physical_address);
    appendUInt64(binding.source_frame);
    appendUInt64(binding.destination_frame);
    appendUInt64(binding.epoch);
    appendUInt64(binding.ticket_id);
    encoded.insert(encoded.end(), binding.ciphertext_digest.begin(),
                   binding.ciphertext_digest.end());

    return sha256Bytes(encoded.data(), encoded.size());
}

const char* pageStateName(PageState state) noexcept {
    switch (state) {
    case PageState::Normal:
        return "Normal";
    case PageState::SecurePrivate:
        return "SecurePrivate";
    case PageState::Shared:
        return "Shared";
    case PageState::PagingOut:
        return "PagingOut";
    case PageState::Pinned:
        return "Pinned";
    }
    return "Unknown";
}

const char* accessModeName(AccessMode access) noexcept {
    switch (access) {
    case AccessMode::None:
        return "None";
    case AccessMode::ReadOnly:
        return "ReadOnly";
    case AccessMode::ReadWrite:
        return "ReadWrite";
    case AccessMode::Execute:
        return "Execute";
    }
    return "Unknown";
}

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok:
        return "Ok";
    case ErrorCode::InvalidArgument:
        return "InvalidArgument";
    case ErrorCode::SvmNotFound:
        return "SvmNotFound";
    case ErrorCode::SvmAlreadyExists:
        return "SvmAlreadyExists";
    case ErrorCode::SvmAlreadySecure:
        return "SvmAlreadySecure";
    case ErrorCode::PageNotFound:
        return "PageNotFound";
    case ErrorCode::PageAlreadyRegistered:
        return "PageAlreadyRegistered";
    case ErrorCode::StateConflict:
        return "StateConflict";
    case ErrorCode::NotSecurePrivate:
        return "NotSecurePrivate";
    case ErrorCode::NotShared:
        return "NotShared";
    case ErrorCode::NotPinned:
        return "NotPinned";
    case ErrorCode::PinnedPage:
        return "PinnedPage";
    case ErrorCode::SharedPage:
        return "SharedPage";
    case ErrorCode::PagingOutPage:
        return "PagingOutPage";
    case ErrorCode::ConcurrentPageOut:
        return "ConcurrentPageOut";
    case ErrorCode::HostMappingDenied:
        return "HostMappingDenied";
    case ErrorCode::HostMappingMissing:
        return "HostMappingMissing";
    case ErrorCode::DuplicateHostFrame:
        return "DuplicateHostFrame";
    case ErrorCode::FrameNotBound:
        return "FrameNotBound";
    case ErrorCode::ContentNotCleared:
        return "ContentNotCleared";
    case ErrorCode::ClearEvidenceInvalid:
        return "ClearEvidenceInvalid";
    case ErrorCode::HostMappingStillPresent:
        return "HostMappingStillPresent";
    case ErrorCode::NotTargetSvm:
        return "NotTargetSvm";
    case ErrorCode::DigestMismatch:
        return "DigestMismatch";
    case ErrorCode::EpochRollback:
        return "EpochRollback";
    case ErrorCode::EpochMismatch:
        return "EpochMismatch";
    case ErrorCode::CrossLpidReuse:
        return "CrossLpidReuse";
    case ErrorCode::TicketNotFound:
        return "TicketNotFound";
    case ErrorCode::TicketConsumed:
        return "TicketConsumed";
    case ErrorCode::FrameMismatch:
        return "FrameMismatch";
    case ErrorCode::AnomalyQuarantined:
        return "AnomalyQuarantined";
    }
    return "Unknown";
}

PageOwnershipMonitor::PageOwnershipMonitor(DigestFunction digest_function,
                                             AuditSink audit_sink)
    : digest_function_(digest_function
                            ? std::move(digest_function)
                            : DigestFunction{defaultPageAuthenticationDigest}),
      audit_sink_(std::move(audit_sink)) {}

void PageOwnershipMonitor::setAuditSink(AuditSink audit_sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    audit_sink_ = std::move(audit_sink);
}

void PageOwnershipMonitor::emitEventLocked(AuditEventType type,
                                             const PageKey* page,
                                             ErrorCode code,
                                             std::string detail,
                                             FrameNumber frame,
                                             Epoch epoch) {
    if (!audit_sink_) {
        return;
    }

    AuditEvent event;
    event.sequence = next_event_sequence_++;
    event.type = type;
    event.code = code;
    if (page != nullptr) {
        event.page = *page;
    }
    event.frame = frame;
    event.epoch = epoch;
    event.detail = std::move(detail);
    audit_sink_(event);
}

void PageOwnershipMonitor::quarantineLocked(PageRecord& page,
                                              ErrorCode code,
                                              std::string detail,
                                              Epoch observed_epoch) {
    ++stats_.anomaly_count;
    page.version++;

    AnomalyRecord anomaly;
    anomaly.sequence = next_event_sequence_++;
    anomaly.code = code;
    anomaly.observed_epoch = observed_epoch;
    anomaly.detail = detail;
    page.anomaly = std::move(anomaly);

    emitEventLocked(AuditEventType::SecurityAnomaly, &page.key, code,
                    std::move(detail), page.host_frame, observed_epoch);
}

Digest PageOwnershipMonitor::authenticateLocked(
    const PageAuthenticationBinding& binding) const {
    return digest_function_(binding);
}

Status PageOwnershipMonitor::validatePageOrder(std::uint64_t page_order) const {
    if (page_order != kPageShift) {
        return Status::failure(
            ErrorCode::InvalidArgument,
            "only 64 KiB pages (page order 16) are supported");
    }
    return Status::success();
}

bool PageOwnershipMonitor::hasActiveHostMappingsLocked(
    const PageKey& key) const {
    for (const auto& [mapping_id, mapping] : mappings_) {
        (void)mapping_id;
        if (mapping.page == key) {
            return true;
        }
    }
    return false;
}

Status PageOwnershipMonitor::registerSvm(Lpid lpid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (svms_.find(lpid) != svms_.end()) {
        return Status::failure(ErrorCode::SvmAlreadyExists,
                               "LPID is already registered");
    }

    SvmRecord svm;
    svm.lpid = lpid;
    svm.registered_sequence = next_event_sequence_++;
    svms_.emplace(lpid, svm);
    ++stats_.svm_count;

    emitEventLocked(AuditEventType::SvmRegistered, nullptr, ErrorCode::Ok,
                     "registered SVM LPID " + std::to_string(lpid));
    return Status::success();
}

Status PageOwnershipMonitor::registerPage(const PageRegistration& request) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (request.guest_physical_address == 0 ||
        !isSixteenKibAligned(request.guest_physical_address)) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "guest physical address must be 64 KiB aligned");
    }
    if (request.host_frame == 0) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "host frame number must be nonzero");
    }
    if (svms_.find(request.lpid) == svms_.end()) {
        return Status::failure(ErrorCode::SvmNotFound,
                               "LPID is not registered");
    }

    const PageKey key{request.lpid, request.guest_physical_address};
    if (pages_.find(key) != pages_.end()) {
        return Status::failure(ErrorCode::PageAlreadyRegistered,
                               "guest physical page is already registered");
    }

    const auto frame_it = frames_.find(request.host_frame);
    if (frame_it != frames_.end() && frame_it->second.owner != key) {
        ++stats_.duplicate_frame_count;
        emitEventLocked(AuditEventType::DuplicateFrameRejected, &key,
                        ErrorCode::DuplicateHostFrame,
                        "host frame is already mounted by another guest page",
                        request.host_frame);
        return Status::failure(ErrorCode::DuplicateHostFrame,
                                "same host frame is owned by another page");
    }

    PageRecord page;
    page.key = key;
    page.state = PageState::Normal;
    page.host_frame = request.host_frame;
    page.private_registered =
        request.intent == RegistrationIntent::Private;
    page.version = 1;

    frames_.emplace(request.host_frame,
                    FrameBinding{request.host_frame, key,
                                FrameRole::PageBacking, 0});
    pages_.emplace(key, std::move(page));
    ++stats_.page_count;

    emitEventLocked(AuditEventType::PageRegistered, &key, ErrorCode::Ok,
                    page.private_registered
                        ? "private page registered before ESM"
                        : "normal page registered",
                    request.host_frame);
    return Status::success();
}

Status PageOwnershipMonitor::enterSecureMode(Lpid lpid) {
    std::lock_guard<std::mutex> lock(mutex_);

    const auto svm_it = svms_.find(lpid);
    if (svm_it == svms_.end()) {
        return Status::failure(ErrorCode::SvmNotFound, "LPID is not registered");
    }
    if (svm_it->second.secure_mode) {
        return Status::failure(ErrorCode::SvmAlreadySecure,
                               "SVM has already entered secure mode");
    }

    std::vector<PageKey> private_pages;
    for (const auto& [key, page] : pages_) {
        if (key.lpid != lpid || !page.private_registered) {
            continue;
        }
        if (page.state != PageState::Normal) {
            return Status::failure(
                ErrorCode::StateConflict,
                "registered private page is not in Normal state before ESM");
        }
        private_pages.push_back(key);
    }

    for (const PageKey& key : private_pages) {
        PageRecord& page = pages_.at(key);
        page.state = PageState::SecurePrivate;
        page.epoch = 0;
        page.version++;
        emitEventLocked(AuditEventType::PrivatePageEncrypted, &key,
                        ErrorCode::Ok, "ESM converted registered private page",
                        page.host_frame, page.epoch);
    }

    svm_it->second.secure_mode = true;
    ++stats_.esm_count;
    emitEventLocked(AuditEventType::EsmEntered, nullptr, ErrorCode::Ok,
                    "SVM entered secure mode; converted " +
                        std::to_string(private_pages.size()) + " private pages");
    return Status::success();
}

Status PageOwnershipMonitor::clearPrivateContent(
    const ClearPrivateContentRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);

    const PageKey key{request.lpid, request.guest_physical_address};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        return Status::failure(ErrorCode::PageNotFound, "guest page is unknown");
    }
    PageRecord& page = page_it->second;

    if (page.anomaly.has_value()) {
        return Status::failure(ErrorCode::AnomalyQuarantined,
                               "page is quarantined after a security anomaly");
    }
    if (request.actor_lpid != request.lpid) {
        return Status::failure(ErrorCode::NotTargetSvm,
                               "private content may only be cleared by the owner SVM");
    }
    if (page.state != PageState::SecurePrivate) {
        return Status::failure(ErrorCode::NotSecurePrivate,
                               "only a SecurePrivate page can be cleared");
    }
    if (!request.full_64kib_zero_verified) {
        return Status::failure(ErrorCode::ClearEvidenceInvalid,
                               "full 64 KiB zeroing evidence is required");
    }

    page.private_content_cleared = true;
    page.version++;
    emitEventLocked(AuditEventType::ClearanceRecorded, &key, ErrorCode::Ok,
                    "private content zeroing recorded", page.host_frame);
    return Status::success();
}

Status PageOwnershipMonitor::sharePage(const SharePageRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);

    const PageKey key{request.target_lpid, request.guest_physical_address};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        return Status::failure(ErrorCode::PageNotFound, "guest page is unknown");
    }
    PageRecord& page = page_it->second;

    if (page.anomaly.has_value()) {
        return Status::failure(ErrorCode::AnomalyQuarantined,
                               "page is quarantined after a security anomaly");
    }

    if (request.caller_lpid != request.target_lpid ||
        request.target_lpid != key.lpid) {
        emitEventLocked(AuditEventType::ShareRequested, &key,
                        ErrorCode::NotTargetSvm,
                        "UV_SHARE_PAGE rejected because caller is not target SVM");
        return Status::failure(ErrorCode::NotTargetSvm,
                               "UV_SHARE_PAGE must be initiated by the target SVM");
    }

    if (page.state == PageState::Pinned) {
        return Status::failure(ErrorCode::PinnedPage,
                               "pinned page cannot be shared");
    }
    if (page.state == PageState::PagingOut) {
        return Status::failure(ErrorCode::PagingOutPage,
                               "paging-out page cannot be shared");
    }
    if (page.state == PageState::Shared) {
        return Status::failure(ErrorCode::StateConflict,
                               "page is already shared");
    }
    if (page.state != PageState::SecurePrivate) {
        return Status::failure(ErrorCode::NotSecurePrivate,
                               "only SecurePrivate pages can be shared");
    }
    if (!page.private_content_cleared) {
        emitEventLocked(AuditEventType::ShareRequested, &key,
                        ErrorCode::ContentNotCleared,
                        "UV_SHARE_PAGE rejected before private content was cleared");
        return Status::failure(ErrorCode::ContentNotCleared,
                               "private content must be zeroed before sharing");
    }

    page.state = PageState::Shared;
    page.version++;
    ++stats_.share_count;
    emitEventLocked(AuditEventType::ShareRequested, &key, ErrorCode::Ok,
                    "target SVM explicitly requested sharing");
    emitEventLocked(AuditEventType::PageShared, &key, ErrorCode::Ok,
                    "page transitioned SecurePrivate to Shared", page.host_frame);
    return Status::success();
}

Status PageOwnershipMonitor::unsharePage(const UnsharePageRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);

    const PageKey key{request.lpid, request.guest_physical_address};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        return Status::failure(ErrorCode::PageNotFound, "guest page is unknown");
    }
    PageRecord& page = page_it->second;

    if (page.anomaly.has_value()) {
        return Status::failure(ErrorCode::AnomalyQuarantined,
                               "page is quarantined after a security anomaly");
    }
    if (page.state != PageState::Shared) {
        return Status::failure(ErrorCode::NotShared,
                               "only a Shared page can be unshared");
    }
    if (page.host_mapping_count != 0 || hasActiveHostMappingsLocked(key)) {
        emitEventLocked(AuditEventType::UnshareRequested, &key,
                        ErrorCode::HostMappingStillPresent,
                        "UV_UNSHARE_PAGE rejected while host mapping remains");
        return Status::failure(ErrorCode::HostMappingStillPresent,
                                "host must unmap the shared page first");
    }

    page.state = PageState::SecurePrivate;
    page.private_content_cleared = false;
    page.version++;
    ++stats_.unshare_count;
    emitEventLocked(AuditEventType::UnshareRequested, &key, ErrorCode::Ok,
                    "host mapping removed; unshare accepted");
    emitEventLocked(AuditEventType::PageRestoredPrivate, &key, ErrorCode::Ok,
                    "page transitioned Shared to SecurePrivate", page.host_frame);
    return Status::success();
}

HostMappingResult PageOwnershipMonitor::mapHostPage(
    const HostMapRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    HostMappingResult result;

    if (request.guest_physical_address == 0 ||
        !isSixteenKibAligned(request.guest_physical_address)) {
        result.status = Status::failure(ErrorCode::InvalidArgument,
                                       "guest physical address must be 64 KiB aligned");
        return result;
    }

    const PageKey key{request.lpid, request.guest_physical_address};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        result.status = Status::failure(ErrorCode::PageNotFound,
                                       "guest page is unknown");
        return result;
    }
    PageRecord& page = page_it->second;

    if (page.anomaly.has_value()) {
        result.status = Status::failure(ErrorCode::AnomalyQuarantined,
                                        "page is quarantined after a security anomaly");
        return result;
    }

    const FrameNumber effective_frame =
        request.frame == 0 ? page.host_frame : request.frame;
    if (effective_frame == 0) {
        result.status = Status::failure(ErrorCode::InvalidArgument,
                                         "host frame number must be nonzero");
        return result;
    }

    const auto frame_it = frames_.find(effective_frame);
    if (frame_it == frames_.end()) {
        emitEventLocked(AuditEventType::HostMappingDenied, &key,
                        ErrorCode::FrameNotBound,
                        "requested host frame is not bound to this page",
                        effective_frame);
        result.status = Status::failure(ErrorCode::FrameNotBound,
                                        "host frame is not registered");
        return result;
    }
    if (frame_it->second.owner != key) {
        ++stats_.duplicate_frame_count;
        emitEventLocked(AuditEventType::DuplicateFrameRejected, &key,
                        ErrorCode::DuplicateHostFrame,
                        "mapping would mount one physical frame under two pages",
                        effective_frame);
        result.status = Status::failure(ErrorCode::DuplicateHostFrame,
                                        "physical frame is already mounted elsewhere");
        return result;
    }

    bool mapping_allowed = false;
    if (page.state == PageState::Normal || page.state == PageState::Shared) {
        mapping_allowed = true;
    } else if (page.state == PageState::PagingOut && page.outbound.has_value() &&
               page.outbound->destination_frame == effective_frame) {
        mapping_allowed = true;
    } else if (page.state == PageState::Pinned &&
               (page.state_before_pin == PageState::Normal ||
                page.state_before_pin == PageState::Shared)) {
        mapping_allowed = true;
    }

    if (!mapping_allowed) {
        ++stats_.host_mapping_denied_count;
        emitEventLocked(AuditEventType::HostMappingDenied, &key,
                        ErrorCode::HostMappingDenied,
                        "host mapping of private or protected page was intercepted",
                        effective_frame, page.epoch);
        result.status = Status::failure(
            ErrorCode::HostMappingDenied,
            "host is not allowed to map this ownership state");
        return result;
    }

    const MappingId mapping_id = next_mapping_id_++;
    HostMapping mapping;
    mapping.mapping_id = mapping_id;
    mapping.page = key;
    mapping.frame = effective_frame;
    mapping.access = request.access;

    mappings_.emplace(mapping_id, mapping);
    ++page.host_mapping_count;
    ++frame_it->second.mapping_count;
    ++stats_.host_mapping_count;

    result.mapping = mapping;
    result.status = Status::success();
    emitEventLocked(AuditEventType::HostMappingAllowed, &key, ErrorCode::Ok,
                    "host mapping " + std::to_string(mapping_id) + " allowed",
                    effective_frame);
    return result;
}

Status PageOwnershipMonitor::unmapHostPage(MappingId mapping_id) {
    std::lock_guard<std::mutex> lock(mutex_);

    const auto mapping_it = mappings_.find(mapping_id);
    if (mapping_it == mappings_.end()) {
        return Status::failure(ErrorCode::HostMappingMissing,
                               "host mapping handle is unknown");
    }

    const HostMapping mapping = mapping_it->second;
    const auto page_it = pages_.find(mapping.page);
    if (page_it != pages_.end() && page_it->second.host_mapping_count > 0) {
        --page_it->second.host_mapping_count;
    }
    const auto frame_it = frames_.find(mapping.frame);
    if (frame_it != frames_.end() && frame_it->second.mapping_count > 0) {
        --frame_it->second.mapping_count;
    }

    mappings_.erase(mapping_it);
    emitEventLocked(AuditEventType::HostMappingRemoved, &mapping.page,
                    ErrorCode::Ok,
                    "host mapping " + std::to_string(mapping_id) + " removed",
                    mapping.frame);
    return Status::success();
}

Status PageOwnershipMonitor::unmapAllHostPages(Lpid lpid,
                                                 GuestPhysicalAddress gpa) {
    std::lock_guard<std::mutex> lock(mutex_);
    const PageKey key{lpid, gpa};

    std::vector<MappingId> mapping_ids;
    for (const auto& [mapping_id, mapping] : mappings_) {
        if (mapping.page == key) {
            mapping_ids.push_back(mapping_id);
        }
    }

    for (MappingId mapping_id : mapping_ids) {
        const auto mapping_it = mappings_.find(mapping_id);
        if (mapping_it == mappings_.end()) {
            continue;
        }
        const HostMapping mapping = mapping_it->second;
        const auto page_it = pages_.find(key);
        if (page_it != pages_.end() && page_it->second.host_mapping_count > 0) {
            --page_it->second.host_mapping_count;
        }
        const auto frame_it = frames_.find(mapping.frame);
        if (frame_it != frames_.end() && frame_it->second.mapping_count > 0) {
            --frame_it->second.mapping_count;
        }
        mappings_.erase(mapping_it);
        emitEventLocked(AuditEventType::HostMappingRemoved, &key, ErrorCode::Ok,
                         "host mapping removed during bulk unmap", mapping.frame);
    }
    return Status::success();
}

Status PageOwnershipMonitor::pinPage(Lpid lpid, GuestPhysicalAddress gpa) {
    std::lock_guard<std::mutex> lock(mutex_);
    const PageKey key{lpid, gpa};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        return Status::failure(ErrorCode::PageNotFound, "guest page is unknown");
    }
    PageRecord& page = page_it->second;

    if (page.anomaly.has_value()) {
        return Status::failure(ErrorCode::AnomalyQuarantined,
                               "page is quarantined after a security anomaly");
    }
    if (page.state == PageState::PagingOut) {
        return Status::failure(ErrorCode::PagingOutPage,
                               "cannot pin a page during page-out");
    }

    if (page.state == PageState::Pinned) {
        ++page.pin_count;
    } else {
        page.state_before_pin = page.state;
        page.state = PageState::Pinned;
        page.pin_count = 1;
    }
    page.version++;
    emitEventLocked(AuditEventType::PinApplied, &key, ErrorCode::Ok,
                    "page pin lease applied", page.host_frame);
    return Status::success();
}

Status PageOwnershipMonitor::unpinPage(Lpid lpid, GuestPhysicalAddress gpa) {
    std::lock_guard<std::mutex> lock(mutex_);
    const PageKey key{lpid, gpa};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        return Status::failure(ErrorCode::PageNotFound, "guest page is unknown");
    }
    PageRecord& page = page_it->second;

    if (page.state != PageState::Pinned) {
        return Status::failure(ErrorCode::NotPinned, "page is not pinned");
    }

    if (page.pin_count > 0) {
        --page.pin_count;
    }
    if (page.pin_count == 0) {
        page.state = page.state_before_pin;
        page.state_before_pin = PageState::Normal;
    }
    page.version++;
    emitEventLocked(AuditEventType::PinReleased, &key, ErrorCode::Ok,
                    "page pin lease released", page.host_frame);
    return Status::success();
}

PageOutResult PageOwnershipMonitor::pageOut(const PageOutRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    PageOutResult result;

    const Status order_status = validatePageOrder(request.page_order);
    if (!order_status.ok()) {
        result.status = order_status;
        return result;
    }
    if (request.guest_physical_address == 0 ||
        !isSixteenKibAligned(request.guest_physical_address)) {
        result.status = Status::failure(ErrorCode::InvalidArgument,
                                       "guest physical address must be 64 KiB aligned");
        return result;
    }
    if (request.destination_frame == 0) {
        result.status = Status::failure(ErrorCode::InvalidArgument,
                                       "destination real frame must be nonzero");
        return result;
    }

    const PageKey key{request.lpid, request.guest_physical_address};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        result.status = Status::failure(ErrorCode::PageNotFound,
                                       "guest page is unknown");
        return result;
    }
    PageRecord& page = page_it->second;

    if (page.anomaly.has_value()) {
        result.status = Status::failure(ErrorCode::AnomalyQuarantined,
                                       "page is quarantined after a security anomaly");
        return result;
    }
    if (page.state == PageState::PagingOut) {
        ++stats_.race_count;
        emitEventLocked(AuditEventType::RaceDetected, &key,
                        ErrorCode::ConcurrentPageOut,
                        "concurrent H_SVM_PAGE_OUT raced an active page-out",
                        request.destination_frame);
        result.status = Status::failure(
            ErrorCode::ConcurrentPageOut,
            "another page-out is already active for this page");
        return result;
    }
    if (page.state == PageState::Shared) {
        result.status = Status::failure(ErrorCode::SharedPage,
                                       "shared page cannot be paged out privately");
        return result;
    }
    if (page.state == PageState::Pinned) {
        result.status = Status::failure(ErrorCode::PinnedPage,
                                       "pinned page cannot be paged out");
        return result;
    }
    if (page.state != PageState::SecurePrivate) {
        result.status = Status::failure(ErrorCode::NotSecurePrivate,
                                       "only SecurePrivate pages can be paged out");
        return result;
    }
    if (request.destination_frame == page.host_frame) {
        result.status = Status::failure(ErrorCode::FrameMismatch,
                                       "destination frame must differ from secure frame");
        return result;
    }

    const auto frame_it = frames_.find(request.destination_frame);
    if (frame_it != frames_.end() && frame_it->second.owner != key) {
        ++stats_.duplicate_frame_count;
        emitEventLocked(AuditEventType::DuplicateFrameRejected, &key,
                        ErrorCode::DuplicateHostFrame,
                        "page-out destination frame is double-mounted",
                        request.destination_frame);
        result.status = Status::failure(ErrorCode::DuplicateHostFrame,
                                       "destination host frame belongs to another page");
        return result;
    }
    if (page.epoch == std::numeric_limits<Epoch>::max()) {
        result.status = Status::failure(ErrorCode::InvalidArgument,
                                       "encryption epoch counter exhausted");
        return result;
    }

    const Epoch bound_epoch = page.epoch + 1;
    const TicketId ticket_id = next_ticket_id_++;

    OutboundTicket ticket;
    ticket.ticket_id = ticket_id;
    ticket.page = key;
    ticket.source_frame = page.host_frame;
    ticket.destination_frame = request.destination_frame;
    ticket.epoch = bound_epoch;
    ticket.ciphertext_digest = request.ciphertext_digest;
    ticket.created_sequence = next_event_sequence_++;

    PageAuthenticationBinding binding;
    binding.lpid = key.lpid;
    binding.guest_physical_address = key.guest_physical_address;
    binding.source_frame = ticket.source_frame;
    binding.destination_frame = ticket.destination_frame;
    binding.epoch = ticket.epoch;
    binding.ticket_id = ticket.ticket_id;
    binding.ciphertext_digest = ticket.ciphertext_digest;
    ticket.authentication_digest = authenticateLocked(binding);

    tickets_.emplace(ticket_id, ticket);
    ciphertext_tickets_[ticket.ciphertext_digest] = ticket_id;

    if (frame_it == frames_.end()) {
        frames_.emplace(request.destination_frame,
                        FrameBinding{request.destination_frame, key,
                                    FrameRole::OutboundCiphertext, 0});
    } else {
        frame_it->second.role = FrameRole::OutboundCiphertext;
    }

    page.epoch = bound_epoch;
    page.state = PageState::PagingOut;
    page.outbound = ticket;
    page.version++;
    ++stats_.page_out_count;

    emitEventLocked(AuditEventType::PageOutAccepted, &key, ErrorCode::Ok,
                    "H_SVM_PAGE_OUT accepted; sealing epoch " +
                        std::to_string(bound_epoch),
                    request.destination_frame, bound_epoch);
    emitEventLocked(AuditEventType::PageOutBound, &key, ErrorCode::Ok,
                    "epoch and authentication digest bound to ciphertext",
                    request.destination_frame, bound_epoch);

    result.status = Status::success();
    result.ticket = ticket;
    return result;
}

PageInResult PageOwnershipMonitor::pageIn(const PageInRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    PageInResult result;

    const Status order_status = validatePageOrder(request.page_order);
    if (!order_status.ok()) {
        result.status = order_status;
        return result;
    }
    if (request.guest_physical_address == 0 ||
        !isSixteenKibAligned(request.guest_physical_address)) {
        result.status = Status::failure(ErrorCode::InvalidArgument,
                                       "guest physical address must be 64 KiB aligned");
        return result;
    }
    if (request.source_frame == 0 || request.ticket_id == 0) {
        result.status = Status::failure(ErrorCode::InvalidArgument,
                                       "source frame and outbound ticket are required");
        return result;
    }

    const PageKey key{request.lpid, request.guest_physical_address};
    const auto page_it = pages_.find(key);
    if (page_it == pages_.end()) {
        result.status = Status::failure(ErrorCode::PageNotFound,
                                       "guest page is unknown");
        return result;
    }
    PageRecord& page = page_it->second;
    result.state = page.state;

    if (page.anomaly.has_value()) {
        result.status = Status::failure(ErrorCode::AnomalyQuarantined,
                                       "page is quarantined after a security anomaly");
        return result;
    }

    const auto ticket_it = tickets_.find(request.ticket_id);
    if (ticket_it == tickets_.end()) {
        result.status = Status::failure(ErrorCode::TicketNotFound,
                                       "outbound ciphertext ticket is unknown");
        return result;
    }
    OutboundTicket& ticket = ticket_it->second;

    if (!(ticket.page == key)) {
        quarantineLocked(page, ErrorCode::CrossLpidReuse,
                         "old ciphertext ticket was reused by another LPID/GPA",
                         request.epoch);
        result.state = page.state;
        result.status = Status::failure(ErrorCode::CrossLpidReuse,
                                       "ciphertext belongs to a different SVM page");
        return result;
    }

    const auto ciphertext_it =
        ciphertext_tickets_.find(request.ciphertext_digest);
    if (ciphertext_it != ciphertext_tickets_.end()) {
        const auto cipher_ticket_it = tickets_.find(ciphertext_it->second);
        if (cipher_ticket_it != tickets_.end() &&
            !(cipher_ticket_it->second.page == key)) {
            quarantineLocked(page, ErrorCode::CrossLpidReuse,
                             "ciphertext digest is bound to another LPID",
                             request.epoch);
            result.state = page.state;
            result.status = Status::failure(ErrorCode::CrossLpidReuse,
                                           "ciphertext identity is reused across LPIDs");
            return result;
        }
    }

    if (request.epoch < page.epoch ||
        request.epoch < page.last_accepted_epoch) {
        quarantineLocked(page, ErrorCode::EpochRollback,
                         "page-in epoch is older than the page monotonic epoch",
                         request.epoch);
        result.state = page.state;
        result.status = Status::failure(ErrorCode::EpochRollback,
                                       "encryption epoch regressed");
        return result;
    }
    if (request.epoch != ticket.epoch) {
        quarantineLocked(page, ErrorCode::EpochMismatch,
                         "page-in epoch does not match outbound binding",
                         request.epoch);
        result.state = page.state;
        result.status = Status::failure(ErrorCode::EpochMismatch,
                                       "epoch does not match the sealed ticket");
        return result;
    }
    if (ticket.consumed) {
        quarantineLocked(page, ErrorCode::TicketConsumed,
                         "outbound ciphertext ticket was already consumed",
                         request.epoch);
        result.state = page.state;
        result.status = Status::failure(ErrorCode::TicketConsumed,
                                       "ciphertext ticket replay is rejected");
        return result;
    }

    if (page.state != PageState::PagingOut || !page.outbound.has_value() ||
        page.outbound->ticket_id != ticket.ticket_id) {
        result.status = Status::failure(
            ErrorCode::StateConflict,
            "page has no active matching page-out binding");
        return result;
    }
    if (page.state == PageState::Shared || page.state == PageState::Pinned) {
        result.status = Status::failure(
            page.state == PageState::Shared ? ErrorCode::SharedPage
                                            : ErrorCode::PinnedPage,
            "page frame is shared or pinned during page-in");
        return result;
    }
    if (request.source_frame != ticket.destination_frame) {
        quarantineLocked(page, ErrorCode::FrameMismatch,
                         "page-in source frame does not match outbound destination",
                         request.epoch);
        result.state = page.state;
        result.status = Status::failure(ErrorCode::FrameMismatch,
                                       "source real frame mismatch");
        return result;
    }
    if (!constantTimeEqual(request.ciphertext_digest, ticket.ciphertext_digest)) {
        quarantineLocked(page, ErrorCode::DigestMismatch,
                         "ciphertext digest differs from outbound binding",
                         request.epoch);
        result.state = page.state;
        result.status = Status::failure(ErrorCode::DigestMismatch,
                                       "ciphertext authentication summary mismatch");
        return result;
    }

    PageAuthenticationBinding expected_binding;
    expected_binding.lpid = ticket.page.lpid;
    expected_binding.guest_physical_address =
        ticket.page.guest_physical_address;
    expected_binding.source_frame = ticket.source_frame;
    expected_binding.destination_frame = ticket.destination_frame;
    expected_binding.epoch = ticket.epoch;
    expected_binding.ticket_id = ticket.ticket_id;
    expected_binding.ciphertext_digest = ticket.ciphertext_digest;
    const Digest expected_authentication = authenticateLocked(expected_binding);

    if (!constantTimeEqual(request.authentication_digest,
                           ticket.authentication_digest) ||
        !constantTimeEqual(expected_authentication,
                           ticket.authentication_digest)) {
        quarantineLocked(page, ErrorCode::DigestMismatch,
                         "authentication digest mismatch on page-in",
                         request.epoch);
        result.state = page.state;
        result.status = Status::failure(ErrorCode::DigestMismatch,
                                       "authentication summary mismatch");
        return result;
    }

    ticket.consumed = true;
    page.last_accepted_epoch = ticket.epoch;
    page.state = PageState::SecurePrivate;
    page.private_content_cleared = false;
    page.outbound.reset();
    page.version++;
    result.state = PageState::SecurePrivate;
    result.accepted_epoch = ticket.epoch;

    const auto outbound_frame_it = frames_.find(ticket.destination_frame);
    if (outbound_frame_it != frames_.end() &&
        outbound_frame_it->second.mapping_count == 0) {
        frames_.erase(outbound_frame_it);
    }

    ++stats_.page_in_count;
    emitEventLocked(AuditEventType::PageInAccepted, &key, ErrorCode::Ok,
                   "H_SVM_PAGE_IN authentication and epoch checks passed",
                   request.source_frame, ticket.epoch);
    emitEventLocked(AuditEventType::PageInRestored, &key, ErrorCode::Ok,
                   "page restored to SecurePrivate", page.host_frame,
                   ticket.epoch);
    return result;
}

std::optional<PageRecord> PageOwnershipMonitor::page(
    Lpid lpid, GuestPhysicalAddress guest_physical_address) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = pages_.find(PageKey{lpid, guest_physical_address});
    if (it == pages_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::vector<PageRecord> PageOwnershipMonitor::pagesForLpid(Lpid lpid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<PageRecord> result;
    for (const auto& [key, page] : pages_) {
        if (key.lpid == lpid) {
            result.push_back(page);
        }
    }
    return result;
}

std::optional<OutboundTicket> PageOwnershipMonitor::outboundTicket(
    TicketId ticket_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = tickets_.find(ticket_id);
    if (it == tickets_.end()) {
        return std::nullopt;
    }
    return it->second;
}

MonitorStats PageOwnershipMonitor::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

} // namespace pef
