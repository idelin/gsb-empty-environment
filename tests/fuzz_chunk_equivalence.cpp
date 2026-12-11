#include "mxf_klv/mxf_klv.hpp"
#include "mxf_klv/recording_listener.hpp"

#include <algorithm>
#include <iostream>
#include <random>
#include <vector>

using namespace mxf_klv;
using Bytes = std::vector<Byte>;

Bytes ber(std::uint64_t length) {
    if (length < 0x80) return {static_cast<Byte>(length)};
    std::size_t count = 0;
    for (std::uint64_t x = length; x; x >>= 8) ++count;
    Bytes out{static_cast<Byte>(0x80U | count)};
    for (std::size_t i = count; i-- > 0;)
        out.push_back(static_cast<Byte>((length >> (8U * i)) & 0xFFU));
    return out;
}

Bytes random_bytes(std::mt19937& rng, std::size_t size) {
    Bytes result(size);
    for (Byte& value : result) value = static_cast<Byte>(rng() & 0xFFU);
    return result;
}

Key random_key(std::mt19937& rng, bool force_prefix) {
    Key key{};
    for (Byte& value : key) value = static_cast<Byte>(rng() & 0xFFU);
    if (force_prefix) {
        key[0] = 0x06;
        key[1] = 0x0E;
        key[2] = 0x2B;
        key[3] = 0x34;
    }
    return key;
}

RecordingListener run(const Bytes& stream, const std::vector<std::size_t>& cuts) {
    RecordingListener listener;
    Parser parser(listener);
    std::size_t offset = 0;
    std::size_t cut_index = 0;
    while (offset < stream.size()) {
        std::size_t size = cuts.empty() ? stream.size() : cuts[cut_index % cuts.size()];
        size = std::max<std::size_t>(1, std::min(size, stream.size() - offset));
        parser.feed(std::span<const Byte>(stream.data() + offset, size));
        offset += size;
        ++cut_index;
    }
    parser.finish();
    return listener;
}

bool same(const RecordingListener& a, const RecordingListener& b, unsigned seed,
          const std::vector<std::size_t>& cuts) {
    if (a.events != b.events) {
        std::cerr << "MISMATCH seed=" << seed << " cuts=";
        for (std::size_t cut : cuts) std::cerr << cut << ',';
        std::cerr << " counts=" << a.events.size() << '/' << b.events.size()
                  << '\n';
        for (std::size_t i = 0; i < std::min(a.events.size(), b.events.size()); ++i) {
            if (a.events[i] != b.events[i]) {
                const auto& x = a.events[i];
                const auto& y = b.events[i];
                std::cerr << " index=" << i << " types=" << static_cast<int>(x.type)
                          << '/' << static_cast<int>(y.type)
                          << " offsets=" << x.offset << '/' << y.offset
                          << " lengths=" << x.length << '/' << y.length
                          << " data=" << x.data.size() << '/' << y.data.size()
                          << " errors=" << static_cast<int>(x.error.code)
                          << '/' << static_cast<int>(y.error.code) << '\n';
                break;
            }
        }
        return false;
    }
    return true;
}

int main() {
    std::mt19937 seed_rng(0x12345678U);
    for (unsigned seed = 1; seed <= 3000; ++seed) {
        std::mt19937 rng(seed * 2654435761U);
        Bytes stream;
        const int items = 1 + rng() % 9;
        for (int item = 0; item < items; ++item) {
            Key key;
            const int kind = rng() % 12;
            if (kind < 4) {
                const auto partition = static_cast<PartitionKind>(1 + rng() % 3);
                const auto status = static_cast<PartitionStatus>(1 + rng() % 4);
                key = partition_pack_key(partition, status);
            } else if (kind == 4) {
                key = make_key({0x06,0x0e,0x2b,0x34,0x02,0x05,0x01,0x01,
                                0x0d,0x01,0x02,0x01,0x01,0x01,0x01,0x00});
            } else if (kind == 5) {
                key = make_key({0x06,0x0e,0x2b,0x34,0x01,0x01,0x01,0x02,
                                0x03,0x01,0x02,0x10,0x01,0x00,0x00,0x00});
            } else if (kind == 6) {
                key = make_key({0x06,0x0e,0x2b,0x34,0x02,0x05,0x01,0x01,
                                0x0d,0x01,0x02,0x01,0x01,0x11,0x01,0x00});
            } else if (kind == 7) {
                key = make_key({0x06,0x0e,0x2b,0x34,0x01,0x02,0x01,0x01,
                                0x0d,0x01,0x03,0x01,0x01,0x00,0x00,0x00});
            } else {
                key = random_key(rng, (rng() % 3) != 0);
            }

            std::size_t value_size = rng() % 260;
            if (seed % 37 == 0 && item == items - 1) value_size = 130000 + rng() % 2000;
            Bytes value = random_bytes(rng, value_size);
            const bool indefinite = (rng() % 17 == 0);
            stream.insert(stream.end(), key.begin(), key.end());
            if (indefinite) {
                stream.push_back(0x80);
                stream.insert(stream.end(), value.begin(), value.end());
                if (rng() % 2 == 0) stream.insert(stream.end(), {0x00, 0x00});
            } else {
                const Bytes length = ber(value_size);
                stream.insert(stream.end(), length.begin(), length.end());
                stream.insert(stream.end(), value.begin(), value.end());
            }
        }
        if (rng() % 4 == 0 && !stream.empty()) {
            stream[rng() % stream.size()] ^= static_cast<Byte>(1U << (rng() % 8));
        }

        RecordingListener whole = run(stream, {});
        const std::vector<std::vector<std::size_t>> cut_sets = {
            {1}, {2}, {3}, {7}, {1, 3, 5}, {16}, {31, 127}, {1, 257, 4096}};
        for (const auto& cuts : cut_sets) {
            RecordingListener split = run(stream, cuts);
            if (!same(whole, split, seed, cuts)) return 1;
        }
        std::vector<std::size_t> random_cuts;
        for (std::size_t offset = 0; offset < stream.size();) {
            std::size_t cut = 1 + rng() % 64;
            cut = std::min(cut, stream.size() - offset);
            random_cuts.push_back(cut);
            offset += cut;
        }
        RecordingListener random_split = run(stream, random_cuts);
        if (!same(whole, random_split, seed, random_cuts)) return 1;
    }

    for (unsigned seed = 1; seed <= 1000; ++seed) {
        std::mt19937 rng(seed + 999U);
        Bytes stream = random_bytes(rng, rng() % 1200);
        RecordingListener whole = run(stream, {});
        for (std::size_t cut : {1U, 2U, 3U, 17U, 128U}) {
            RecordingListener split = run(stream, {cut});
            if (!same(whole, split, 100000 + seed, {cut})) return 1;
        }
    }

    std::cout << "fuzz chunk equivalence OK\n";
    return 0;
}
