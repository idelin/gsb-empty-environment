#ifndef SMB311_PREAUTH_HPP
#define SMB311_PREAUTH_HPP

#include "smb311/bytes.hpp"
#include "smb311/sha512.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace smb311 {

class PreauthIntegrity {
public:
    using Digest = Sha512::Digest;

    PreauthIntegrity() noexcept;

    void reset() noexcept;
    void update(ByteSpan smb2_message);

    const Digest& digest() const noexcept { return digest_; }
    Validation verify(ByteSpan expected) const noexcept;

    static Digest compute(const std::vector<ByteSpan>& messages);

private:
    Digest digest_;
};

}  // namespace smb311

#endif
