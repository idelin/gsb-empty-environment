#pragma once

#include "engine.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

namespace link16 {

// Tactical payload delivered to a J-series consumer only after the engine has
// fully authenticated and de-duplicated the frame.
struct DeliveredPayload {
    JSeriesHeader jHeader{};
    SlotCoordinate coordinate{};
    uint64_t linearSlot = 0;
    std::vector<uint8_t> payload;
};

using PayloadHandler = std::function<void(const DeliveredPayload&)>;

// Payload scheduling module: sits between the slot frame de-capsulation layer
// and tactical J-message consumers. Routing is by J-series label
// (family.number), then family, then a default handler.
class PayloadScheduler {
public:
    explicit PayloadScheduler(Link16SecurityEngine& engine);

    void registerHandler(uint8_t family, uint8_t number, PayloadHandler handler);
    void registerFamilyHandler(uint8_t family, PayloadHandler handler);
    void setDefaultHandler(PayloadHandler handler);

    // Feed one decapsulated slot frame. Returns the engine result; handlers
    // run only when `result.accepted` is true.
    OpenResult dispatch(const std::vector<uint8_t>& wire);

    std::size_t deliveredCount() const;
    const std::vector<DeliveredPayload>& deliveries() const;

private:
    Link16SecurityEngine& engine_;
    std::map<std::pair<uint8_t, uint8_t>, PayloadHandler> exactHandlers_;
    std::map<uint8_t, PayloadHandler> familyHandlers_;
    PayloadHandler defaultHandler_;
    std::vector<DeliveredPayload> deliveries_;
};

} // namespace link16
