#include "mxf_klv/mxf_klv.hpp"

#include <fstream>
#include <iostream>
#include <vector>

using namespace mxf_klv;

class SummaryListener : public EventListener {
public:
    std::uint64_t items = 0;
    std::uint64_t local_tags = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t errors = 0;

    void on_event(const Event& event) override {
        switch (event.type) {
        case Event::Type::ItemStart:
            ++items;
            std::cout << "item offset=" << event.offset
                      << " class=" << item_class_name(event.item)
                      << " partition="
                      << partition_kind_name(event.partition)
                      << " length=" << event.length << '\n';
            break;
        case Event::Type::LocalTagStart:
            ++local_tags;
            std::cout << "  tag=0x" << std::hex << event.local_tag
                      << std::dec << " length=" << event.length << '\n';
            break;
        case Event::Type::PayloadChunk:
        case Event::Type::LocalValueChunk:
            payload_bytes += event.data.size();
            break;
        case Event::Type::Error:
            ++errors;
            std::cerr << "error " << error_code_name(event.error.code)
                      << " at offset " << event.error.offset << ": "
                      << event.error.message << '\n';
            break;
        default:
            break;
        }
    }
};

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <file.mxf>\n";
        return 1;
    }

    std::ifstream file(argv[1], std::ios::binary);
    if (!file) {
        std::cerr << "cannot open " << argv[1] << '\n';
        return 1;
    }

    SummaryListener listener;
    Parser parser(listener);
    std::vector<Byte> buffer(64U * 1024U);

    while (file) {
        file.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
        const std::streamsize count = file.gcount();
        if (count > 0) {
            parser.feed(std::span<const Byte>(
                buffer.data(), static_cast<std::size_t>(count)));
        }
    }
    parser.finish();

    std::cout << "bytes=" << parser.bytes_fed() << " items="
              << listener.items << " local_tags=" << listener.local_tags
              << " payload_bytes=" << listener.payload_bytes
              << " errors=" << listener.errors << '\n';
    return listener.errors == 0 ? 0 : 2;
}
