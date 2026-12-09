#include "aper/encoder.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <sys/resource.h>
#include <vector>

int main(int argc, char** argv) {
    using namespace aper;
    const uint64_t target_bytes =
        argc > 1 ? std::strtoull(argv[1], nullptr, 10) : (1ull << 30);

    auto schema = types::sequence(
        {
            types::field("sequence", types::integer(0, 65535)),
            types::field("payload", types::octet_string(0, 65536)),
            types::field("tail", types::fixed_bit_string(16)),
            types::field("mode", types::enumerated({"a", "b", "c"})),
        },
        {types::extension_field("ext", types::integer(0, 65535))}, true);

    Value message;
    message.kind = TypeKind::Sequence;
    Field seq;
    seq.name = "sequence";
    seq.present = true;
    seq.value.kind = TypeKind::Integer;
    seq.value.integer = 7;
    Field payload;
    payload.name = "payload";
    payload.present = true;
    payload.value.kind = TypeKind::OctetString;
    auto octets = std::make_shared<OctetStringValue>();
    octets->data.resize(65536);
    for (size_t i = 0; i < octets->data.size(); ++i)
        octets->data[i] = static_cast<uint8_t>(i * 31u);
    payload.value.octet_string = octets;
    Field tail;
    tail.name = "tail";
    tail.present = true;
    tail.value.kind = TypeKind::BitString;
    auto bits = std::make_shared<BitStringValue>();
    bits->bit_length = 16;
    bits->data = {0xA5, 0x5A};
    tail.value.bit_string = bits;
    Field mode;
    mode.name = "mode";
    mode.present = true;
    mode.value.kind = TypeKind::Enumerated;
    mode.value.enum_index = 1;
    message.fields = {seq, payload, tail, mode};

    Encoder encoder(schema);
    const auto encoded = encoder.encode(message);
    std::printf("message bytes: %zu\n", encoded.size());

    Decoder decoder(schema, [](const Event&) {});
    uint64_t fed = 0;
    uint64_t messages = 0;
    auto start = std::chrono::steady_clock::now();
    while (fed < target_bytes) {
        uint64_t remaining = target_bytes - fed;
        uint64_t take = std::min<uint64_t>(remaining, 1ull << 20);
        // Feed integral numbers of messages so the stream remains well formed.
        take = (take / encoded.size()) * encoded.size();
        if (take == 0) take = encoded.size();
        uint64_t copies = take / encoded.size();
        for (uint64_t i = 0; i < copies; ++i) {
            decoder.feed(encoded.data(), encoded.size());
            ++messages;
        }
        fed += take;
    }
    Status st = decoder.finish();
    auto end = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration_cast<std::chrono::duration<double>>(end - start)
            .count();
    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    const double max_rss_mib = usage.ru_maxrss / (1024.0 * 1024.0);
#else
    const double max_rss_mib = usage.ru_maxrss / 1024.0;
#endif
    const double mb_per_second = fed / seconds / (1024.0 * 1024.0);
    std::printf("bytes=%llu messages=%llu seconds=%.3f throughput=%.1f MiB/s "
                "maxrss=%.1f MiB status=%d\n",
                (unsigned long long)fed, (unsigned long long)messages,
                seconds, mb_per_second, max_rss_mib,
                static_cast<int>(st));
    return 0;
}
