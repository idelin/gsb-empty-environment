#include "rot_verify/policy.hpp"

#include "rot_verify/sha384.hpp"

namespace rot_verify {

bool bundled_sha384_callback(ByteSpan data, Digest48& digest) {
    digest = Sha384::hash(data);
    return true;
}

}  // namespace rot_verify
