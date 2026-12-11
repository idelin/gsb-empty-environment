#include "step21/parser.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

constexpr std::uint64_t kMaxResidentKiB = 24u * 1024u;

struct NullSink final : step21::EventSink {
    std::uint64_t entities = 0;
    void on_entity(step21::Entity&&) override { ++entities; }
};

long peak_rss_kib() {
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return -1;
    }
    return usage.ru_maxrss / 1024;
#else
    return -1;
#endif
}

} // namespace

int main(int argc, char** argv) {
    const std::uint64_t target_entities =
        argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1000000u;

    NullSink sink;
    step21::Parser parser(sink);
    std::string pending;
    pending.reserve(64u * 1024u);
    std::uint64_t bytes = 0;

    const auto flush = [&]() {
        parser.feed(pending);
        bytes += pending.size();
        pending.clear();
    };

    pending += "ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('AP242'));\nENDSEC;\nDATA;\n";
    for (std::uint64_t i = 1; i <= target_entities; ++i) {
        pending += '#';
        pending += std::to_string(i);
        pending += "=MANIFOLD_SOLID_BREP('streaming entity ',#";
        pending += std::to_string(i == 1 ? 1 : i - 1);
        pending += ",CARTESIAN_POINT('p',(1.25,-2.5,3.75)),BOOLEAN(.T.),$,*,(1,2,3),"
                   "(A('x'),B(";
        pending += std::to_string(i);
        pending += ")));\n";
        if (pending.size() >= 56u * 1024u) {
            flush();
        }
    }
    pending += "ENDSEC;\nEND-ISO-10303-21;\n";
    flush();
    parser.finish();

    const long rss = peak_rss_kib();
    std::printf("%llu bytes, %llu entities, %llu diagnostics, peak RSS %ld KiB "
                "(limit %llu KiB)\n",
                static_cast<unsigned long long>(bytes),
                static_cast<unsigned long long>(sink.entities),
                static_cast<unsigned long long>(parser.statistics().diagnostics), rss,
                static_cast<unsigned long long>(kMaxResidentKiB));
    if (parser.statistics().diagnostics != 0 || sink.entities != target_entities + 1) {
        return EXIT_FAILURE;
    }
    if (rss > 0 && static_cast<std::uint64_t>(rss) > kMaxResidentKiB) {
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
