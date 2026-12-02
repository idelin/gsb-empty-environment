#ifndef ZRTP_RETAINED_SECRET_HPP
#define ZRTP_RETAINED_SECRET_HPP

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "bytes.hpp"
#include "crypto.hpp"
#include "error.hpp"
#include "messages.hpp"

namespace zrtp {

struct RetainedSecretRecord {
    Zid peer_zid{};
    Bytes rs1;
    Bytes rs2;
    bool sas_verified = false;
    std::uint64_t expires_at = 0;
};

class RetainedSecretCache {
public:
    void put(const RetainedSecretRecord& record);
    void erase(const Zid& peer_zid);
    const RetainedSecretRecord* find(const Zid& peer_zid) const;
    RetainedSecretRecord* find(const Zid& peer_zid);
    std::size_t size() const noexcept { return records_.size(); }

    // Derives the RFC 6189 64-bit secret identifier for one role.
    static Result<Mac> secret_id(const CryptoCallbacks& crypto,
                                ByteView secret, bool initiator,
                                const Digest* aux_hello_h3 = nullptr);

    // Selects the shared secret that both DHPart halves committed to. An empty
    // result means no retained secret is present; this is not an error. A
    // non-empty result is the s1 value to include in s0.
    static Result<Bytes> select_shared_secret(
        const CryptoCallbacks& crypto, const RetainedSecretRecord& record,
        bool sender_is_initiator, const DhPartMessage& sender_dhpart);

private:
    std::map<std::string, RetainedSecretRecord> records_;
};

class ReplayGuard {
public:
    explicit ReplayGuard(std::size_t capacity = 4096) : capacity_(capacity) {}

    bool seen(const Zid& peer_zid, const Digest& hvi) const;
    Status consume(const Zid& peer_zid, const Digest& hvi);
    void clear();

private:
    std::size_t capacity_;
    std::set<std::string> seen_;
    std::vector<std::string> order_;

    static std::string key(const Zid& peer_zid, const Digest& hvi);
};

}  // namespace zrtp

#endif  // ZRTP_RETAINED_SECRET_HPP
