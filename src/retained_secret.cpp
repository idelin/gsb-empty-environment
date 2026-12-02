#include "zrtp/retained_secret.hpp"

#include <algorithm>

#include "zrtp/auth.hpp"

namespace zrtp {

namespace {

std::string zid_key(const Zid& zid) {
    return bytes_to_hex(zid);
}

}  // namespace

void RetainedSecretCache::put(const RetainedSecretRecord& record) {
    records_[zid_key(record.peer_zid)] = record;
}

void RetainedSecretCache::erase(const Zid& peer_zid) {
    records_.erase(zid_key(peer_zid));
}

const RetainedSecretRecord* RetainedSecretCache::find(
    const Zid& peer_zid) const {
    const auto it = records_.find(zid_key(peer_zid));
    return it == records_.end() ? nullptr : &it->second;
}

RetainedSecretRecord* RetainedSecretCache::find(const Zid& peer_zid) {
    const auto it = records_.find(zid_key(peer_zid));
    return it == records_.end() ? nullptr : &it->second;
}

Result<Mac> RetainedSecretCache::secret_id(
    const CryptoCallbacks& crypto, ByteView secret, bool initiator,
    const Digest* aux_hello_h3) {
    if (secret.empty()) {
        return Result<Mac>::failure(ErrorCode::RetainedSecretMismatch,
                                    "retained secret is empty");
    }
    ByteView label;
    const std::string initiator_label = "Initiator";
    const std::string responder_label = "Responder";
    if (initiator) {
        label = ByteView(initiator_label);
    } else {
        label = ByteView(responder_label);
    }
    if (aux_hello_h3 != nullptr) {
        return compute_mac8(crypto, secret, view_of(*aux_hello_h3));
    }
    return compute_mac8(crypto, secret, label);
}

Result<Bytes> RetainedSecretCache::select_shared_secret(
    const CryptoCallbacks& crypto, const RetainedSecretRecord& record,
    bool sender_is_initiator, const DhPartMessage& sender_dhpart) {
    if (record.rs1.empty() && record.rs2.empty()) {
        return Result<Bytes>::success(Bytes{});
    }

    auto rs1_id = record.rs1.empty()
                      ? Result<Mac>::failure(ErrorCode::RetainedSecretMismatch,
                                             "rs1 is absent")
                      : secret_id(crypto, ByteView(record.rs1),
                                  sender_is_initiator);
    if (!rs1_id && !record.rs1.empty()) {
        return Result<Bytes>(rs1_id.error());
    }
    auto rs2_id = record.rs2.empty()
                      ? Result<Mac>::failure(ErrorCode::RetainedSecretMismatch,
                                             "rs2 is absent")
                      : secret_id(crypto, ByteView(record.rs2),
                                  sender_is_initiator);
    if (!rs2_id && !record.rs2.empty()) {
        return Result<Bytes>(rs2_id.error());
    }

    if (rs1_id && rs1_id.value() == sender_dhpart.rs1_id) {
        return Result<Bytes>::success(record.rs1);
    }
    if (rs1_id && rs1_id.value() == sender_dhpart.rs2_id) {
        return Result<Bytes>::success(record.rs1);
    }
    if (rs2_id && rs2_id.value() == sender_dhpart.rs1_id) {
        return Result<Bytes>::success(record.rs2);
    }
    if (rs2_id && rs2_id.value() == sender_dhpart.rs2_id) {
        return Result<Bytes>::success(record.rs2);
    }
    return Result<Bytes>::success(Bytes{});
}

bool ReplayGuard::seen(const Zid& peer_zid, const Digest& hvi) const {
    return seen_.find(key(peer_zid, hvi)) != seen_.end();
}

Status ReplayGuard::consume(const Zid& peer_zid, const Digest& hvi) {
    const std::string token = key(peer_zid, hvi);
    if (seen_.find(token) != seen_.end()) {
        return Status::failure(
            ErrorCode::ReplayDetected,
            "this peer ZID/hvi transcript has already been accepted");
    }
    if (capacity_ == 0) {
        return Status::success();
    }
    if (seen_.size() >= capacity_) {
        const std::string oldest = order_.front();
        order_.erase(order_.begin());
        seen_.erase(oldest);
    }
    seen_.insert(token);
    order_.push_back(token);
    return Status::success();
}

void ReplayGuard::clear() {
    seen_.clear();
    order_.clear();
}

std::string ReplayGuard::key(const Zid& peer_zid, const Digest& hvi) {
    return zid_key(peer_zid) + ":" + bytes_to_hex(hvi);
}

}  // namespace zrtp
