#include "zmtp/socket.hpp"

#include "zmtp/context.hpp"

#include <utility>

namespace zmtp {

Socket::Socket(Context& context, SocketType type, SocketOptions options)
    : context_(context), type_(type), options_(std::move(options)) {}

std::vector<Bytes> Socket::routingIds() const {
    std::vector<Bytes> ids;
    ids.reserve(routerPeers_.size());
    for (const auto& entry : routerPeers_) ids.push_back(entry.first);
    return ids;
}

std::size_t Socket::peerCount() const {
    if (type_ == SocketType::Router) return routerPeers_.size();
    std::size_t open = 0;
    for (Link* link : links_) {
        if (link != nullptr && link->open()) ++open;
    }
    return open;
}

std::optional<Message> Socket::recv() {
    if (incoming_.empty()) return std::nullopt;
    Message message = std::move(incoming_.front());
    incoming_.pop_front();
    return message;
}

Link* Socket::selectDealerLink() {
    if (links_.empty()) return nullptr;
    // Round-robin over currently open links (DEALER load-balances peers).
    for (std::size_t offset = 0; offset < links_.size(); ++offset) {
        const std::size_t index = (dealerCursor_ + offset) % links_.size();
        Link* link = links_[index];
        if (link != nullptr && link->open()) {
            dealerCursor_ = (index + 1) % links_.size();
            return link;
        }
    }
    return nullptr;
}

SendStatus Socket::send(Message message) {
    ++sentCount_;
    return type_ == SocketType::Router ? sendRouter(std::move(message))
                                       : sendDealer(std::move(message));
}

SendStatus Socket::sendDealer(Message message) {
    Link* link = selectDealerLink();
    if (link == nullptr) return SendStatus::NoLink;
    const int side = link->sideOf(this);
    if (side < 0) return SendStatus::NoLink;
    if (!link->enqueue(side, std::move(message), options_.hwm)) {
        ++hwmDroppedCount_;
        return SendStatus::HwmDrop;
    }
    return SendStatus::Ok;
}

SendStatus Socket::sendRouter(Message message) {
    if (message.parts.empty()) return SendStatus::EmptyMessage;

    // ROUTER strips the leading routing-id frame.
    Bytes routingId = std::move(message.parts.front());
    message.parts.erase(message.parts.begin());

    auto it = routerPeers_.find(routingId);
    if (it == routerPeers_.end() || it->second.link == nullptr ||
        !it->second.link->open()) {
        if (options_.routerMandatory) {
            ++mandatoryErrorCount_;
            return SendStatus::Unreachable;
        }
        ++silentDiscardCount_;
        return SendStatus::SilentDrop;
    }

    Link* link = it->second.link;
    const int routerSide = it->second.routerSide;
    if (!link->enqueue(routerSide, std::move(message), options_.hwm)) {
        ++hwmDroppedCount_;
        return SendStatus::HwmDrop;
    }
    return SendStatus::Ok;
}

}  // namespace zmtp
