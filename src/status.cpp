#include "tls13_guard/tls13_guard.hpp"

namespace tls13_guard {

Status Status::success() {
    return Status{};
}

Status Status::failure(ErrorCode code, std::string message) {
    Status result;
    result.code = code;
    result.message = std::move(message);
    return result;
}

}  // namespace tls13_guard
