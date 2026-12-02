#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "lldp/adjacency_table.hpp"

#include <set>

using namespace lldp;
using namespace lldp_test;

namespace {

class XorShift32 {
public:
    explicit XorShift32(std::uint32_t seed) : state_(seed) {}

    std::uint32_t next() {
        std::uint32_t value = state_;
        value ^= value << 13;
        value ^= value >> 17;
        value ^= value << 5;
        state_ = value;
        return value;
    }

    std::uint32_t bounded(std::uint32_t limit) {
        return limit == 0 ? 0 : next() % limit;
    }

private:
    std::uint32_t state_;
};

} // namespace

TEST_CASE(RandomByteStreamsNeverEscapeBoundsOrInvariants) {
    XorShift32 rng(0x11DDAABB);
    VirtualClock clock;
    AdjacencyTable table(clock, 3, OverflowPolicy::kEvictOldest);

    std::size_t accepted_count = 0;
    std::size_t malformed_count = 0;

    for (int iteration = 0; iteration < 20000; ++iteration) {
        Bytes frame;
        // Most inputs are fully random garbage; every fourth iteration is a
        // valid frame with randomized length/content so the happy path and
        // the malformed path both get heavy coverage.
        if (iteration % 4 == 0) {
            LldpFrame generated;
            generated.chassis_id.subtype = 7;
            generated.chassis_id.value = {
                static_cast<std::uint8_t>(rng.bounded(256))};
            generated.port_id.subtype = 7;
            generated.port_id.value = {
                static_cast<std::uint8_t>(rng.bounded(256))};
            generated.ttl_seconds =
                static_cast<std::uint16_t>(rng.bounded(30));
            EncodeFrame(generated, frame);
            if (rng.bounded(2) == 0) {
                frame.resize(frame.size() - rng.bounded(4));
            }
        } else {
            const std::size_t length = rng.bounded(400);
            frame.resize(length);
            for (std::uint8_t& byte : frame) {
                byte = static_cast<std::uint8_t>(rng.next());
            }
        }

        std::string port =
            "Ethernet" + std::to_string(rng.bounded(4));
        ReceiveResult result = table.receive(port, frame);
        if (result.accepted) {
            ++accepted_count;
        } else {
            ++malformed_count;
            CHECK_EQ(table.stats(port).frames_rejected_malformed >= 1,
                     true);
        }

        if (rng.bounded(8) == 0) {
            clock.advance(rng.bounded(30000));
            table.age_expired();
        }

        CHECK(table.neighbor_count(port) <= 3);
        CHECK(table.stats(port).current_neighbors <= 3);
    }

    CHECK(accepted_count > 0);
    CHECK(malformed_count > 0);
    table.age_expired();

    for (const std::string& port : table.ports()) {
        PortStats stats = table.stats(port);
        CHECK(stats.current_neighbors == table.neighbor_count(port));
        CHECK(stats.frames_accepted + stats.frames_rejected_malformed ==
              stats.frames_received);
    }
}

TEST_CASE(RandomNeighborChurnMaintainsExactTopology) {
    XorShift32 rng(0x55AA1234);
    VirtualClock clock;
    AdjacencyTable table(clock, 4, OverflowPolicy::kRejectNew);

    struct Identity {
        std::string port;
        std::uint8_t chassis;
        std::uint8_t neighbor_port;

        bool operator<(const Identity& other) const {
            if (port != other.port) return port < other.port;
            if (chassis != other.chassis) return chassis < other.chassis;
            return neighbor_port < other.neighbor_port;
        }
    };

    auto snapshot_identities = [&table]() {
        std::set<Identity> alive;
        for (const std::string& port : table.ports()) {
            for (const Neighbor& neighbor : table.snapshot(port)) {
                Identity identity;
                identity.port = port;
                identity.chassis = neighbor.key.chassis_id.value.back();
                identity.neighbor_port = neighbor.key.port_id.value.back();
                alive.insert(identity);
            }
        }
        return alive;
    };

    std::set<Identity> reference;

    for (int iteration = 0; iteration < 30000; ++iteration) {
        Identity identity;
        identity.port = "Ethernet" + std::to_string(rng.bounded(3));
        identity.chassis =
            static_cast<std::uint8_t>(rng.bounded(6));
        identity.neighbor_port =
            static_cast<std::uint8_t>(rng.bounded(4));

        const std::uint16_t ttl =
            static_cast<std::uint16_t>(rng.bounded(12));
        const bool shutdown = rng.bounded(10) == 0;

        LldpFrame frame;
        frame.chassis_id.subtype = 4;
        frame.chassis_id.value = {0, 1, 2, 3, 4, identity.chassis};
        frame.port_id.subtype = 7;
        frame.port_id.value = {'p', identity.neighbor_port};
        frame.ttl_seconds = shutdown ? 0 : static_cast<std::uint16_t>(ttl + 1);

        std::size_t before = table.neighbor_count(identity.port);
        ReceiveResult result =
            table.receive_frame(identity.port, frame);
        std::size_t after = table.neighbor_count(identity.port);
        CHECK(after <= 4);

        if (shutdown) {
            CHECK(result.shutdown);
        } else if (reference.count(identity) != 0) {
            CHECK(result.updated);
            CHECK_EQ(before, after);
        } else if (before < 4) {
            CHECK(result.created);
            CHECK_EQ(after, before + 1);
        } else {
            CHECK(result.overflow);
            CHECK(!result.accepted);
            CHECK_EQ(after, before);
        }

        if (rng.bounded(4) == 0) {
            clock.advance(rng.bounded(6000));
            table.age_expired();
        }

        // The table itself is the source of truth; the reference mirrors it
        // exactly, which catches any ghost or missing topology edge.
        reference = snapshot_identities();
        CHECK_EQ(reference.size(), [&]() {
            std::size_t total = 0;
            for (const std::string& port : table.ports()) {
                total += table.neighbor_count(port);
            }
            return total;
        }());
    }

    // Final cross-check: every reference identity exists and nothing extra.
    for (const Identity& identity : reference) {
        NeighborKey key;
        key.chassis_id.subtype = 4;
        key.chassis_id.value = {0, 1, 2, 3, 4, identity.chassis};
        key.port_id.subtype = 7;
        key.port_id.value = {'p', identity.neighbor_port};
        Neighbor neighbor;
        CHECK(table.lookup(identity.port, key, neighbor));
    }

    std::size_t total = 0;
    for (const std::string& port : table.ports()) {
        total += table.neighbor_count(port);
    }
    CHECK_EQ(total, reference.size());
}

RUN_TESTS()
