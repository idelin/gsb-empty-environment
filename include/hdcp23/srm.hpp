#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <vector>

#include "hdcp23/messages.hpp"
#include "hdcp23/result.hpp"

namespace hdcp23 {

constexpr std::uint8_t kSrmIdHdcp2 = 0x91;

using SrmSignatureVerifier =
    std::function<bool(const ByteVector& signed_body, const ByteVector& signature)>;

struct SrmVrl {
    std::uint16_t generation = 0;
    std::vector<ReceiverId> receiver_ids;
};

struct SrmMessage {
    std::uint8_t srm_id = kSrmIdHdcp2;
    std::uint16_t version = 0;
    std::vector<SrmVrl> vrls;
    ByteVector signature;

    ByteVector signed_body() const;
    ByteVector encode() const;
    static SrmMessage decode(const ByteVector& bytes);
};

class SrmStore {
public:
    explicit SrmStore(SrmSignatureVerifier verifier);

    Status ingest(const ByteVector& raw_srm);
    Status ingest(const SrmMessage& srm);

    bool is_revoked(const ReceiverId& receiver_id) const;
    std::uint16_t current_version() const noexcept { return current_version_; }
    std::size_t revoked_count() const noexcept { return revoked_ids_.size(); }
    const SrmMessage& latest() const { return latest_srm_; }

    void clear();

private:
    Status install_verified(const SrmMessage& srm);

    SrmSignatureVerifier verifier_;
    std::uint16_t current_version_ = 0;
    std::set<ReceiverId> revoked_ids_;
    SrmMessage latest_srm_;
    bool has_srm_ = false;
};

}  // namespace hdcp23
