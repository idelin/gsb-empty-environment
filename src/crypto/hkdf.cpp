#include "crypto/hkdf.h"

#include <cstring>

#include "crypto/hmac_sha256.h"
#include "sscp_internal.h"

namespace sscp {

bool hkdf_sha256(const std::uint8_t* salt, std::size_t salt_len,
                 const std::uint8_t* ikm, std::size_t ikm_len,
                 const std::uint8_t* info, std::size_t info_len,
                 std::uint8_t* out, std::size_t out_len) {
    if (out_len > 255u * 32u) {
        return false;
    }

    std::uint8_t zero_salt[32];
    const std::uint8_t* saltp = salt;
    std::size_t saltl = salt_len;
    if (salt == nullptr || salt_len == 0) {
        std::memset(zero_salt, 0, sizeof(zero_salt));
        saltp = zero_salt;
        saltl = sizeof(zero_salt);
    }

    // Extract.
    std::uint8_t prk[32];
    hmac_sha256(saltp, saltl, ikm, ikm_len, prk);

    // Expand.
    std::uint8_t t[32];
    std::size_t t_len = 0;
    std::uint8_t counter = 1;
    std::size_t done = 0;
    while (done < out_len) {
        // HMAC input = T(prev) || info || counter
        std::uint8_t mac[32];
        {
            HmacSha256 h(prk, sizeof(prk));
            if (t_len > 0) {
                h.update(t, t_len);
            }
            if (info_len > 0) {
                h.update(info, info_len);
            }
            h.update(&counter, 1);
            h.finish(mac);
        }
        std::size_t take = out_len - done;
        if (take > 32) {
            take = 32;
        }
        std::memcpy(out + done, mac, take);
        std::memcpy(t, mac, 32);
        t_len = 32;
        secure_zero(mac, sizeof(mac));
        done += take;
        ++counter;
    }
    secure_zero(prk, sizeof(prk));
    secure_zero(t, sizeof(t));
    return true;
}

} // namespace sscp
