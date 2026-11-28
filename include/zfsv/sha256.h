// Self-contained SHA-256 (FIPS 180-4) used to verify ZIO_CHECKSUM_SHA256
// blocks. No third-party dependencies.
#ifndef ZFSV_SHA256_H
#define ZFSV_SHA256_H

#include <array>
#include <cstddef>
#include <cstdint>

namespace zfsv {

class Sha256 {
  public:
    static constexpr size_t kDigestSize = 32;
    using Digest = std::array<uint8_t, kDigestSize>;

    Sha256();
    void update(const void* data, size_t len);
    Digest final();

    // One-shot convenience helper.
    static Digest hash(const void* data, size_t len);

  private:
    void compress(const uint8_t* block);

    uint32_t h_[8];
    uint8_t buf_[64];
    size_t buf_len_ = 0;
    uint64_t total_len_ = 0; // bytes
};

} // namespace zfsv

#endif // ZFSV_SHA256_H
