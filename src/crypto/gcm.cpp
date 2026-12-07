#include "crypto/gcm.h"

#include <cstring>

#include "crypto/aes.h"
#include "sscp_internal.h"

namespace sscp {

namespace {

// Multiplication in GF(2^128) per NIST SP 800-38D, MSB-first bit ordering.
// Result overwrites X; Y must remain const-ish (local copy used).
void gf_mult(const std::uint8_t X_in[16], const std::uint8_t Y_in[16],
             std::uint8_t out[16]) {
    std::uint8_t z[16] = {0};
    std::uint8_t v[16];
    std::memcpy(v, Y_in, 16);

    for (int i = 0; i < 128; ++i) {
        std::uint8_t bit =
            static_cast<std::uint8_t>(X_in[i / 8] & (0x80 >> (i % 8)));
        if (bit) {
            for (int j = 0; j < 16; ++j) {
                z[j] ^= v[j];
            }
        }
        bool lsb = (v[15] & 0x01) != 0;
        for (int j = 15; j >= 1; --j) {
            v[j] = static_cast<std::uint8_t>((v[j] >> 1) |
                                             (v[j - 1] << 7));
        }
        v[0] = static_cast<std::uint8_t>(v[0] >> 1);
        if (lsb) {
            v[0] ^= 0xe1;
        }
    }
    std::memcpy(out, z, 16);
}

void inc32(std::uint8_t counter[16]) {
    std::uint32_t c = load_be32(counter + 12);
    store_be32(counter + 12, c + 1);
}

} // namespace

Gcm::Gcm(const std::uint8_t key[16]) : aes_(new Aes128(key)) {
    std::memset(h_, 0, sizeof(h_));
    aes_->encrypt_block(h_, h_); // H = E_K(0^128)
}

Gcm::~Gcm() = default;

void Gcm::ghash(const std::uint8_t* aad, std::size_t aad_len,
                const std::uint8_t* ct, std::size_t ct_len,
                std::uint8_t out[16]) const {
    std::uint8_t y[16] = {0};
    std::uint8_t block[16];

    auto absorb = [&](const std::uint8_t* data, std::size_t len) {
        std::size_t off = 0;
        while (off < len) {
            std::size_t take = len - off;
            if (take > 16) {
                take = 16;
            }
            std::memset(block, 0, 16);
            std::memcpy(block, data + off, take);
            for (int i = 0; i < 16; ++i) {
                y[i] ^= block[i];
            }
            gf_mult(y, h_, y);
            off += take;
        }
    };

    absorb(aad, aad_len);
    absorb(ct, ct_len);

    store_be64(block, static_cast<std::uint64_t>(aad_len) * 8);
    store_be64(block + 8, static_cast<std::uint64_t>(ct_len) * 8);
    for (int i = 0; i < 16; ++i) {
        y[i] ^= block[i];
    }
    gf_mult(y, h_, y);
    std::memcpy(out, y, 16);
}

void Gcm::ctr_crypt(const std::uint8_t j0[12], const std::uint8_t* in,
                    std::size_t len, std::uint8_t* out) const {
    std::uint8_t counter[16] = {0};
    std::memcpy(counter, j0, 12); // J0 = IV || 0x00000001
    store_be32(counter + 12, 1);
    inc32(counter); // CTR starts at inc32(J0)

    std::size_t off = 0;
    std::uint8_t ks[16];
    while (off < len) {
        aes_->encrypt_block(counter, ks);
        std::size_t take = len - off;
        if (take > 16) {
            take = 16;
        }
        for (std::size_t i = 0; i < take; ++i) {
            out[off + i] = in[off + i] ^ ks[i];
        }
        off += take;
        inc32(counter);
    }
    secure_zero(ks, sizeof(ks));
}

void Gcm::encrypt(const std::uint8_t iv[12], const std::uint8_t* aad,
                  std::size_t aad_len, const std::uint8_t* pt,
                  std::size_t pt_len, std::uint8_t* ct,
                  std::uint8_t tag[16]) const {
    ctr_crypt(iv, pt, pt_len, ct);

    std::uint8_t s[16];
    ghash(aad, aad_len, ct, pt_len, s);

    std::uint8_t j0[16] = {0};
    std::memcpy(j0, iv, 12);
    store_be32(j0 + 12, 1);
    std::uint8_t ej0[16];
    aes_->encrypt_block(j0, ej0);
    for (int i = 0; i < 16; ++i) {
        tag[i] = s[i] ^ ej0[i];
    }
    secure_zero(s, sizeof(s));
    secure_zero(ej0, sizeof(ej0));
}

bool Gcm::decrypt(const std::uint8_t iv[12], const std::uint8_t* aad,
                  std::size_t aad_len, const std::uint8_t* ct,
                  std::size_t ct_len, const std::uint8_t tag[16],
                  std::uint8_t* pt) const {
    std::uint8_t s[16];
    ghash(aad, aad_len, ct, ct_len, s);

    std::uint8_t j0[16] = {0};
    std::memcpy(j0, iv, 12);
    store_be32(j0 + 12, 1);
    std::uint8_t ej0[16];
    aes_->encrypt_block(j0, ej0);
    std::uint8_t expected[16];
    for (int i = 0; i < 16; ++i) {
        expected[i] = s[i] ^ ej0[i];
    }
    bool ok = ct_equal(expected, tag, 16);
    secure_zero(s, sizeof(s));
    secure_zero(ej0, sizeof(ej0));
    secure_zero(expected, sizeof(expected));
    if (!ok) {
        return false;
    }
    ctr_crypt(iv, ct, ct_len, pt);
    return true;
}

void Gcm::auth_tag(const std::uint8_t iv[12], const std::uint8_t* aad,
                   std::size_t aad_len, const std::uint8_t* data,
                   std::size_t data_len, std::uint8_t tag[16]) const {
    // The plaintext fills the ciphertext slot of GHASH; no CTR is applied.
    std::uint8_t s[16];
    ghash(aad, aad_len, data, data_len, s);
    std::uint8_t j0[16] = {0};
    std::memcpy(j0, iv, 12);
    store_be32(j0 + 12, 1);
    std::uint8_t ej0[16];
    aes_->encrypt_block(j0, ej0);
    for (int i = 0; i < 16; ++i) {
        tag[i] = s[i] ^ ej0[i];
    }
    secure_zero(s, sizeof(s));
    secure_zero(ej0, sizeof(ej0));
}

bool Gcm::auth_verify(const std::uint8_t iv[12], const std::uint8_t* aad,
                      std::size_t aad_len, const std::uint8_t* data,
                      std::size_t data_len,
                      const std::uint8_t tag[16]) const {
    std::uint8_t expected[16];
    auth_tag(iv, aad, aad_len, data, data_len, expected);
    bool ok = ct_equal(expected, tag, 16);
    secure_zero(expected, sizeof(expected));
    return ok;
}

} // namespace sscp
