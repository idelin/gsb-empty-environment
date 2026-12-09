#include "stdf4/stdf4.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace stdf4;

namespace {

std::string hex_encode(const std::vector<std::uint8_t>& bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (std::uint8_t byte : bytes) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0x0F]);
    }
    return result;
}

std::string summarize(const FieldEvent& field) {
    const FieldValue& value = field.value;
    switch (field.type) {
        case DataType::U1:
        case DataType::U2:
        case DataType::U4:
        case DataType::U8:
        case DataType::Nibble:
            return std::to_string(value.uinteger);
        case DataType::I1:
        case DataType::I2:
        case DataType::I4:
        case DataType::I8:
            return std::to_string(value.sinteger);
        case DataType::R4:
        case DataType::R8:
            return std::to_string(value.real);
        case DataType::FixedChar:
        case DataType::VariableChar:
        case DataType::LongVariableChar:
            return "\"" + value.text + "\"";
        case DataType::Binary:
        case DataType::VariableBytes:
            return "bytes[" + std::to_string(value.bytes.size()) + "] " +
                   hex_encode(value.bytes);
        case DataType::BitFieldD:
            return "bits=" + std::to_string(value.bits.bit_count) +
                   " packed=" + hex_encode(value.bits.packed);
        case DataType::NibbleArray:
            return "nibbles[" + std::to_string(value.nibbles.nibbles.size()) + "]";
        case DataType::U1Array:
        case DataType::U2Array:
        case DataType::U4Array:
        case DataType::U8Array:
            return "uints[" + std::to_string(value.integers.size()) + "]";
        case DataType::I1Array:
        case DataType::I2Array:
        case DataType::I4Array:
        case DataType::I8Array:
            return "ints[" + std::to_string(value.signed_integers.size()) + "]";
        case DataType::R4Array:
        case DataType::R8Array:
            return "reals[" + std::to_string(value.reals.size()) + "]";
        case DataType::StringArray:
            return "strings[" + std::to_string(value.strings.size()) + "]";
        case DataType::VariantArray:
            return "variants[" + std::to_string(value.variants.size()) + "]";
        case DataType::ZeroBytes:
            return "B0";
        default:
            return data_type_name(field.type);
    }
}

class DumpListener : public EventListener {
public:
    explicit DumpListener(bool print_fields) : print_fields_(print_fields) {}

    void on_record(const Record& record) override {
        std::printf("%-5s (%3u,%3u) offset=%llu len=%u",
                    record.name.c_str(),
                    static_cast<unsigned>(record.header.type),
                    static_cast<unsigned>(record.header.subtype),
                    static_cast<unsigned long long>(record.header.offset),
                    record.header.length);
        if (record.has_head_num) {
            std::printf(" head=%u", static_cast<unsigned>(record.head_num));
        }
        if (record.has_site_num) {
            std::printf(" site=%u", static_cast<unsigned>(record.site_num));
        }
        if (record.has_site_group) {
            std::printf(" group=%u", static_cast<unsigned>(record.site_group));
        }
        std::printf(" fields=%zu\n", record.fields.size());
        if (print_fields_) {
            for (const FieldEvent& field : record.fields) {
                std::printf("  %-12s @%llu +%u %-10s %s\n",
                            field.name.c_str(),
                            static_cast<unsigned long long>(field.offset),
                            field.encoded_size,
                            data_type_name(field.type),
                            summarize(field).c_str());
            }
        }
    }

private:
    bool print_fields_;
};

int print_usage() {
    std::fprintf(stderr, "usage: stdf_dump [--no-fields] <stdf-file>\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    bool print_fields = true;
    std::string path;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--no-fields") {
            print_fields = false;
        } else if (argument == "--help" || argument == "-h") {
            std::printf("usage: stdf_dump [--no-fields] <stdf-file>\n");
            return 0;
        } else if (path.empty()) {
            path = argument;
        } else {
            return print_usage();
        }
    }
    if (path.empty()) return print_usage();

    DumpListener listener(print_fields);
    const FileOutcome outcome = parse_file(path, listener);
    std::fprintf(stderr, "bytes=%llu records=%llu status=%s",
                 static_cast<unsigned long long>(outcome.bytes),
                 static_cast<unsigned long long>(outcome.records),
                 outcome.status == FeedStatus::Ok ? "ok" : "error");
    if (outcome.error) {
        std::fprintf(stderr, " %s @%llu: %s",
                     outcome.error.category.c_str(),
                     static_cast<unsigned long long>(outcome.error.offset),
                     outcome.error.message.c_str());
    }
    std::fprintf(stderr, "\n");
    return outcome.status == FeedStatus::Ok ? 0 : 1;
}
