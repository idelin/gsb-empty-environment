// End-to-end embedding example: a quiet pipeline behind a No-op fence,
// a CAS conflict, TTL expiry and arbitrary byte-level fragmentation.
#include <cstdio>
#include <random>

#include "mcbin/session.h"
#include "mcbin/store.h"

using namespace mcbin;

namespace {

void append(std::vector<uint8_t>& dst, const std::vector<uint8_t>& frame) {
    dst.insert(dst.end(), frame.begin(), frame.end());
}

std::vector<uint8_t> store_frame(Opcode op, std::string_view key,
                                 std::string_view value, uint32_t flags,
                                 uint32_t ttl, uint64_t cas, uint32_t opaque) {
    uint8_t extras[8];
    write_be32(extras, flags);
    write_be32(extras + 4, ttl);
    std::vector<uint8_t> out;
    encode_request(out, op, key,
                   std::string_view(reinterpret_cast<char*>(extras), 8), value,
                   cas, opaque);
    return out;
}

} // namespace

struct ParsedResponse {
    Opcode opcode;
    Status status;
    uint32_t opaque;
    uint64_t cas;
};

static std::vector<ParsedResponse> parse_responses(const std::vector<uint8_t>& bytes) {
    std::vector<ParsedResponse> result;
    std::size_t offset = 0;
    while (offset + kHeaderSize <= bytes.size()) {
        const uint8_t* h = bytes.data() + offset;
        const uint32_t body = read_be32(h + 8);
        result.push_back({static_cast<Opcode>(h[1]),
                          static_cast<Status>(read_be16(h + 6)), read_be32(h + 12),
                          read_be64(h + 16)});
        offset += kHeaderSize + body;
    }
    return result;
}

int main() {
    ManualClock clock(1'700'000'000);
    Store store(clock);
    Session session(store);

    std::vector<uint8_t> pipeline;
    append(pipeline, store_frame(Opcode::SetQ, "user:1", "alice", 0, 100, 0, 1));
    append(pipeline, store_frame(Opcode::AddQ, "user:1", "bob", 0, 100, 0, 2));
    append(pipeline, store_frame(Opcode::SetQ, "ttl-key", "soon", 0, 30, 0, 3));
    std::vector<uint8_t> getq;
    encode_request(getq, Opcode::GetQ, "user:1", {}, {}, 0, 4);
    append(pipeline, getq);
    std::vector<uint8_t> noop;
    encode_request(noop, Opcode::Noop, {}, {}, {}, 0, 5);
    append(pipeline, noop);

    // Simulate a hostile TCP stream: random 1..8 byte fragments.
    std::mt19937 rng(42);
    std::size_t pos = 0;
    while (pos < pipeline.size()) {
        std::size_t chunk = std::min<std::size_t>(1 + rng() % 8,
                                                  pipeline.size() - pos);
        session.feed(pipeline.data() + pos, chunk);
        session.pump();
        pos += chunk;
    }

    std::printf("== quiet pipeline flushed by No-op (opaque order) ==\n");
    for (const auto& resp : parse_responses(session.drain_output())) {
        std::printf("opcode=%-8s status=0x%04X opaque=%u cas=%llu\n",
                    opcode_name(resp.opcode), static_cast<unsigned>(resp.status),
                    resp.opaque, static_cast<unsigned long long>(resp.cas));
    }
    session.drain_output();

    std::printf("\n== CAS optimistic conflict ==\n");
    uint64_t cas = 0;
    store.mutate(Mutation::Set, "doc", "rev-1", 0, 0, 0, cas);
    const uint64_t stale = cas;
    store.mutate(Mutation::Set, "doc", "rev-2", 0, 0, 0, cas);
    StoreError conflict =
        store.mutate(Mutation::Set, "doc", "rev-3", 0, 0, stale, cas);
    std::printf("stale CAS update -> %s (wire status KEY_EXISTS=0x0002)\n",
                conflict == StoreError::CasMismatch ? "CasMismatch" : "unexpected");

    std::printf("\n== virtual-clock TTL ==\n");
    ItemView item;
    std::printf("at t=%llu ttl-key live: %s\n",
                static_cast<unsigned long long>(clock.now_seconds()),
                store.get("ttl-key", item) == StoreError::Ok ? "yes" : "no");
    clock.advance(31);
    std::printf("at t=%llu ttl-key live: %s (expired)\n",
                static_cast<unsigned long long>(clock.now_seconds()),
                store.get("ttl-key", item) == StoreError::Ok ? "yes" : "no");
    return 0;
}
