#include "zmtp/proxy.hpp"

namespace zmtp {

std::size_t Proxy::pump() {
    std::size_t forwarded = 0;

    while (auto message = front_.recv()) {
        if (back_.send(std::move(*message)) == SendStatus::Ok) ++forwarded;
    }
    while (auto message = back_.recv()) {
        if (front_.send(std::move(*message)) == SendStatus::Ok) ++forwarded;
    }
    return forwarded;
}

}  // namespace zmtp
