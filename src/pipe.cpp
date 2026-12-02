#include "zmtp/pipe.hpp"

#include <algorithm>

namespace zmtp {

std::uint64_t Rng::next() {
    std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

std::size_t Rng::bounded(std::size_t low, std::size_t high) {
    if (high <= low) return low;
    const std::uint64_t span = static_cast<std::uint64_t>(high - low + 1);
    return low + static_cast<std::size_t>(next() % span);
}

BytePipe::BytePipe(ShardPolicy policy) : policy_(std::move(policy)), rng_(policy_.seed) {}

void BytePipe::write(int from, const Byte* data, std::size_t length) {
    if (from != 0 && from != 1) return;
    const int to = 1 - from;
    Endpoint& peer = endpoints_[to];
    if (peer.closed || length == 0 || data == nullptr) return;

    if (!policy_.randomize || policy_.maxChunk == 0 || policy_.minChunk == 0 ||
        length <= policy_.maxChunk) {
        peer.inbound.emplace_back(data, data + length);
        return;
    }

    std::size_t offset = 0;
    while (offset < length) {
        const std::size_t remaining = length - offset;
        std::size_t chunkSize = rng_.bounded(policy_.minChunk, policy_.maxChunk);
        chunkSize = std::min(chunkSize, remaining);
        peer.inbound.emplace_back(data + offset, data + offset + chunkSize);
        offset += chunkSize;
    }
}

void BytePipe::deliver(int to,
                       const std::function<void(const Byte*, std::size_t)>& sink) {
    if ((to != 0 && to != 1) || !sink) return;
    Endpoint& endpoint = endpoints_[to];
    while (!endpoint.inbound.empty()) {
        Bytes chunk = std::move(endpoint.inbound.front());
        endpoint.inbound.pop_front();
        sink(chunk.data(), chunk.size());
    }
}

std::size_t BytePipe::queuedChunks(int to) const {
    if (to != 0 && to != 1) return 0;
    return endpoints_[to].inbound.size();
}

std::size_t BytePipe::queuedBytes(int to) const {
    if (to != 0 && to != 1) return 0;
    std::size_t total = 0;
    for (const Bytes& chunk : endpoints_[to].inbound) total += chunk.size();
    return total;
}

void BytePipe::closeSide(int side) {
    if (side == 0 || side == 1) {
        endpoints_[side].closed = true;
        endpoints_[side].inbound.clear();
    }
}

bool BytePipe::isClosed(int side) const {
    return (side == 0 || side == 1) && endpoints_[side].closed;
}

void BytePipe::closeAll() {
    closeSide(0);
    closeSide(1);
}

}  // namespace zmtp
