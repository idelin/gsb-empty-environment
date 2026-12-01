#ifndef SMB311_SHA512_HPP
#define SMB311_SHA512_HPP

#include "smb311/bytes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace smb311 {

class Sha512 {
public:
    static constexpr std::size_t kDigestSize = 64;
    static constexpr std::size_t kBlockSize = 128;
    using Digest = std::array<std::uint8_t, kDigestSize>;

    Sha512() noexcept;

    Sha512& update(ByteSpan bytes);
    Digest finalize();

    static Digest hash(ByteSpan bytes);

private:
    void transform(const std::uint8_t* block) noexcept;

    std::array<std::uint64_t, 8> state_;
    std::array<std::uint8_t, kBlockSize> buffer_;
    std::size_t buffered_;
    std::uint64_t total_bytes_;
    bool finalized_;
};

}  // namespace smb311

#endif
