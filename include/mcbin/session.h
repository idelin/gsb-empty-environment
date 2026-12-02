#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "mcbin/protocol.h"
#include "mcbin/store.h"

namespace mcbin {

// One connection's protocol state. Feed it arbitrary TCP byte chunks; pump()
// drains complete frames against the shared Store and appends correctly
// ordered binary responses to the output buffer.
//
// Quiet opcodes suppress their success response but always emit an error
// response; the No-op fence flushes the pipeline so quiet successes become
// observable in strict request order. The Opaque field of every response is
// copied verbatim from its originating request.
class Session {
public:
    explicit Session(Store& store);

    // Ingest a byte chunk (fragmentation / sticky packets handled internally).
    void feed(const uint8_t* data, std::size_t length);
    void feed(std::string_view bytes);
    void feed(const std::vector<uint8_t>& bytes);

    // Process every complete frame currently buffered. Returns the number of
    // requests handled. After a fatal framing violation protocol_error() is
    // true and the connection should be closed.
    std::size_t pump();

    // Pending response bytes; pop via drain_output().
    std::size_t output_size() const { return output_.size(); }
    std::vector<uint8_t> drain_output();
    std::string_view output_view() const;

    bool protocol_error() const { return protocol_error_; }
    bool close_requested() const { return close_requested_; }

    void reset();

    // Server version string reported by the Version opcode.
    std::string server_version = "mcbin-1.0";

private:
    void dispatch(const Request& req);
    void emit(Opcode opcode, Status status, std::string_view extras,
              std::string_view key, std::string_view value, uint64_t cas,
              uint32_t opaque);
    void emit_error(Opcode opcode, Status status, uint32_t opaque);
    static bool is_quiet(Opcode opcode);

    Store& store_;
    RequestDecoder decoder_;
    std::vector<uint8_t> output_;
    bool protocol_error_ = false;
    bool close_requested_ = false;
};

} // namespace mcbin
