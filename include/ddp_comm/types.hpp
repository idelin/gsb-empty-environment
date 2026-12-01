#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

namespace ddp {

using Float = float;

enum class ReduceOp : int {
    Sum = 0,
    Max = 1,
    Min = 2,
    Avg = 3,
};

const char* reduceOpName(ReduceOp op);
ReduceOp parseReduceOp(const std::string& name);

class DdpError : public std::runtime_error {
public:
    explicit DdpError(const std::string& message) : std::runtime_error(message) {}
};

class ScheduleError : public DdpError {
public:
    explicit ScheduleError(const std::string& message) : DdpError(message) {}
};

class ChannelError : public DdpError {
public:
    explicit ChannelError(const std::string& message) : DdpError(message) {}
};

class TimeoutError : public DdpError {
public:
    int rank = -1;
    int peer = -1;
    int tag = -1;

    TimeoutError(int rank_, int peer_, int tag_, const std::string& message)
        : DdpError(message), rank(rank_), peer(peer_), tag(tag_) {}
};

class CollectiveAborted : public DdpError {
public:
    explicit CollectiveAborted(const std::string& message) : DdpError(message) {}
};

class DeadlockError : public DdpError {
public:
    explicit DeadlockError(const std::string& message) : DdpError(message) {}
};

struct ChannelStats {
    std::uint64_t messagesSent = 0;
    std::uint64_t messagesRecv = 0;
    std::uint64_t bytesSent = 0;
    std::uint64_t bytesRecv = 0;
    std::size_t maxQueuedBytes = 0;
    std::uint64_t halfDuplexContention = 0;
};

using TensorSet = std::vector<std::vector<Float>>;

}  // namespace ddp
