#include "step21/parser.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

struct NullSink final : step21::EventSink {
    std::uint64_t entities = 0;

    void on_entity(step21::Entity&&) override { ++entities; }
};

std::string make_document(std::size_t entity_count, int mode) {
    std::string text;
    text.reserve(entity_count * 180u + 512u);
    text += "ISO-10303-21;\nHEADER;\n";
    text += "FILE_DESCRIPTION(('benchmark'),'2;1');\n";
    text += "FILE_NAME('benchmark.stp','2026-12-12T00:00:00',('author'),('org'),'preprocessor','system','');\n";
    text += "FILE_SCHEMA(('AP242'));\nENDSEC;\nDATA;\n";
    for (std::size_t i = 1; i <= entity_count; ++i) {
        text += '#';
        const auto append = std::to_string(i);
        text += append;
        if (mode == 0) {
            text += "=A();\n";
        } else if (mode == 1) {
            text += "=MANIFOLD_SOLID_BREP('entity ";
            text += append;
            text += "',#";
            text += std::to_string(i == 1 ? 1 : i - 1);
            text += ",CARTESIAN_POINT('p',(1.25,-2.5,3.75)),BOOLEAN(.T.),$,*,(1,2,3),(A('x'),B(";
            text += std::to_string(i);
            text += ")));\n";
        } else {
            text += "=TEXT('";
            text.append(1024, 'x');
            text += "');\n";
        }
    }
    text += "ENDSEC;\nEND-ISO-10303-21;\n";
    return text;
}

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

void run(const std::string& input, std::size_t entities, bool materialize) {
    NullSink sink;
    step21::Options options;
    options.materialize_values = materialize;
    step21::Parser parser(sink, options);
    const auto begin = std::chrono::steady_clock::now();
    constexpr std::size_t chunk_size = 64u * 1024u;
    for (std::size_t offset = 0; offset < input.size(); offset += chunk_size) {
        const std::size_t count = chunk_size < input.size() - offset ? chunk_size : input.size() - offset;
        parser.feed(std::string_view(input.data() + offset, count));
    }
    parser.finish();
    const auto end = std::chrono::steady_clock::now();

    const double seconds = std::chrono::duration<double>(end - begin).count();
    const double mib = static_cast<double>(input.size()) / (1024.0 * 1024.0);
    std::printf("%s: %.1f MiB, %llu entities, %llu diagnostics, %.3f s, %.1f MiB/s, peak RSS %ld KiB\n",
                materialize ? "materialized" : "scan-only",
                mib, static_cast<unsigned long long>(sink.entities),
                static_cast<unsigned long long>(parser.statistics().diagnostics), seconds,
                mib / seconds, peak_rss_kib());
    if (parser.statistics().diagnostics != 0 || sink.entities != entities + 3) {
        std::exit(1);
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::size_t entities = argc > 1 ? static_cast<std::size_t>(std::strtoull(argv[1], nullptr, 10))
                                          : 200000u;
    for (int mode = 0; mode < 3; ++mode) {
        std::printf("mode %d\n", mode);
        const std::string input = make_document(entities, mode);
        run(input, entities, false);
        run(input, entities, true);
    }
    return 0;
}
