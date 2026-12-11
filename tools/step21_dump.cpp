#include "step21/parser.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace {

const char* section_name(step21::SectionKind kind) {
    switch (kind) {
    case step21::SectionKind::Header:
        return "HEADER";
    case step21::SectionKind::Data:
        return "DATA";
    case step21::SectionKind::Anchor:
        return "ANCHOR";
    case step21::SectionKind::Reference:
        return "REFERENCE";
    }
    return "?";
}

struct Printer final : step21::EventSink {
    void on_document_begin(const step21::DocumentInfo& info) override {
        std::printf("document %llu at byte %llu\n",
                    static_cast<unsigned long long>(info.index),
                    static_cast<unsigned long long>(info.location.byte));
    }

    void on_section_begin(const step21::SectionInfo& info) override {
        std::printf("section %s at %llu:%u:%u\n", section_name(info.kind),
                    static_cast<unsigned long long>(info.location.byte),
                    info.location.line, info.location.column);
    }

    void on_entity(step21::Entity&& entity) override {
        if (entity.has_id) {
            std::printf("entity #%llu %s (%zu parameters)\n",
                        static_cast<unsigned long long>(entity.id), entity.name.c_str(),
                        entity.name.empty() ? entity.parts.size() : entity.parameters.size());
        } else {
            std::printf("header %s (%zu parameters)\n", entity.name.c_str(),
                        entity.parameters.size());
        }
    }

    void on_anchor(const step21::LinkEntry& entry) override {
        std::printf("anchor <%s> -> %llu\n", entry.name.c_str(),
                    static_cast<unsigned long long>(entry.target_id));
    }

    void on_reference(const step21::LinkEntry& entry) override {
        std::printf("reference <%s> target=%d id=%llu resource=%s\n", entry.name.c_str(),
                    static_cast<int>(entry.target_kind),
                    static_cast<unsigned long long>(entry.target_id), entry.resource.c_str());
    }

    void on_section_end(const step21::SectionInfo& info) override {
        std::printf("end section %s (%llu entries)\n", section_name(info.kind),
                    static_cast<unsigned long long>(info.entity_count));
    }

    void on_document_end(const step21::DocumentInfo& info) override {
        std::printf("end document %llu (%llu sections)\n",
                    static_cast<unsigned long long>(info.index),
                    static_cast<unsigned long long>(info.section_count));
    }

    void on_diagnostic(const step21::Diagnostic& diagnostic) override {
        std::fprintf(stderr, "error[%u] at %llu:%u:%u: %s\n",
                     static_cast<unsigned int>(diagnostic.code),
                     static_cast<unsigned long long>(diagnostic.location.byte),
                     diagnostic.location.line, diagnostic.location.column,
                     diagnostic.message.c_str());
    }
};

} // namespace

int main(int argc, char** argv) {
    step21::Options options;
    std::FILE* file = stdin;
    if (argc > 1 && std::strcmp(argv[1], "-") != 0) {
        file = std::fopen(argv[1], "rb");
        if (file == nullptr) {
            std::perror(argv[1]);
            return 2;
        }
    }

    Printer printer;
    step21::Parser parser(printer, options);
    std::array<char, 64 * 1024> buffer{};
    while (true) {
        const std::size_t count = std::fread(buffer.data(), 1, buffer.size(), file);
        if (count != 0) {
            parser.feed(std::string_view(buffer.data(), count));
        }
        if (count < buffer.size()) {
            if (std::ferror(file) != 0) {
                std::perror("read");
                if (file != stdin) {
                    std::fclose(file);
                }
                return 2;
            }
            break;
        }
    }
    if (file != stdin) {
        std::fclose(file);
    }
    parser.finish();
    const auto& stats = parser.statistics();
    std::printf("%llu bytes, %llu documents, %llu sections, %llu entities, "
                "%llu anchors, %llu references, %llu diagnostics\n",
                static_cast<unsigned long long>(stats.bytes_received),
                static_cast<unsigned long long>(stats.documents),
                static_cast<unsigned long long>(stats.sections),
                static_cast<unsigned long long>(stats.entities),
                static_cast<unsigned long long>(stats.anchors),
                static_cast<unsigned long long>(stats.references),
                static_cast<unsigned long long>(stats.diagnostics));
    return stats.diagnostics == 0 ? 0 : 1;
}
