#include "zmtp/types.hpp"

namespace zmtp {

const char* sendStatusName(SendStatus status) {
    switch (status) {
        case SendStatus::Ok: return "Ok";
        case SendStatus::HwmDrop: return "HwmDrop";
        case SendStatus::Unreachable: return "Unreachable";
        case SendStatus::SilentDrop: return "SilentDrop";
        case SendStatus::NoLink: return "NoLink";
        case SendStatus::EmptyMessage: return "EmptyMessage";
    }
    return "Unknown";
}

}  // namespace zmtp
