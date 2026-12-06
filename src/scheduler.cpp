#include "link16/scheduler.hpp"

#include <utility>

namespace link16 {

PayloadScheduler::PayloadScheduler(Link16SecurityEngine& engine) : engine_(engine) {}

void PayloadScheduler::registerHandler(uint8_t family, uint8_t number,
                                      PayloadHandler handler) {
    exactHandlers_[std::make_pair(family, number)] = std::move(handler);
}

void PayloadScheduler::registerFamilyHandler(uint8_t family, PayloadHandler handler) {
    familyHandlers_[family] = std::move(handler);
}

void PayloadScheduler::setDefaultHandler(PayloadHandler handler) {
    defaultHandler_ = std::move(handler);
}

OpenResult PayloadScheduler::dispatch(const std::vector<uint8_t>& wire) {
    OpenResult result = engine_.open(wire);
    if (!result.accepted) {
        return result;
    }

    DeliveredPayload delivery;
    delivery.jHeader = result.jHeader;
    delivery.coordinate = result.coordinate;
    delivery.linearSlot = result.linearSlot;
    // Keep the returned OpenResult intact for the calling de-capsulation module;
    // the scheduler owns an independent copy for routing/history.
    delivery.payload = result.payload;

    deliveries_.push_back(delivery);

    const auto exact =
        exactHandlers_.find(std::make_pair(delivery.jHeader.family, delivery.jHeader.number));
    if (exact != exactHandlers_.end() && exact->second) {
        exact->second(deliveries_.back());
        return result;
    }

    const auto family = familyHandlers_.find(delivery.jHeader.family);
    if (family != familyHandlers_.end() && family->second) {
        family->second(deliveries_.back());
        return result;
    }

    if (defaultHandler_) {
        defaultHandler_(deliveries_.back());
    }
    return result;
}

std::size_t PayloadScheduler::deliveredCount() const {
    return deliveries_.size();
}

const std::vector<DeliveredPayload>& PayloadScheduler::deliveries() const {
    return deliveries_;
}

} // namespace link16
