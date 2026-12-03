#ifndef CV2X_SHA256_HPP
#define CV2X_SHA256_HPP

#include "cv2x/common.hpp"

namespace cv2x {

// Dependency-free SHA-256.  The verifier is callback-driven; this helper is
// provided for hosts that do not already have a SHA-256 implementation and
// for the bundled tests.
Bytes sha256(const Bytes& input);

} // namespace cv2x

#endif // CV2X_SHA256_HPP
