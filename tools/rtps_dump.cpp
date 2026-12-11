#include "rtps_stream/rtps_stream.hpp"

#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

std::string hex(const std::uint8_t* data, std::size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result.push_back(digits[data[i] >> 4]);
        result.push_back(digits[data[i] & 0x0f]);
    }
    return result;
}

std::string jsonEscape(const std::string& value) {
    std::string result;
    result.reserve(value.size() + 8);
    for (char c : value) {
        switch (c) {
            case '"': result += "\\\""; break;
            case '\\': result += "\\\\"; break;
            case '\n': result += "\\n"; break;
            case '\r': result += "\\r"; break;
            case '\t': result += "\\t"; break;
            default: result.push_back(c); break;
        }
    }
    return result;
}

class DumpHandler final : public rtps_stream::EventHandler {
public:
    explicit DumpHandler(bool json_output) : json_(json_output) {}

    void on_header(const rtps_stream::HeaderEvent& e) override {
        if (json_) {
            std::cout << "{\"type\":\"header\",\"offset\":" << e.offset
                      << ",\"major\":" << static_cast<unsigned>(e.major_version)
                      << ",\"minor\":" << static_cast<unsigned>(e.minor_version)
                      << ",\"vendor\":\"" << hex(e.vendor_id.data(), e.vendor_id.size())
                      << "\",\"guid_prefix\":\"" << hex(e.guid_prefix.data(), e.guid_prefix.size())
                      << "\",\"rtps_2_5\":" << (e.rtps_2_5 ? "true" : "false") << "}\n";
        } else {
            std::cout << "RTPS header @" << e.offset << " v"
                      << static_cast<unsigned>(e.major_version) << '.'
                      << static_cast<unsigned>(e.minor_version)
                      << " vendor=" << hex(e.vendor_id.data(), e.vendor_id.size())
                      << " guidPrefix=" << hex(e.guid_prefix.data(), e.guid_prefix.size())
                      << (e.rtps_2_5 ? " [RTPS 2.5]" : "") << '\n';
        }
    }

    void on_submessage_start(const rtps_stream::SubmessageEvent& e) override {
        if (json_) {
            std::cout << "{\"type\":\"submessage\",\"offset\":" << e.offset
                      << ",\"length_offset\":" << e.length_offset
                      << ",\"body_offset\":" << e.body_offset
                      << ",\"end_offset\":" << e.end_offset
                      << ",\"id\":" << static_cast<unsigned>(e.id)
                      << ",\"flags\":" << static_cast<unsigned>(e.flags)
                      << ",\"length\":" << e.length
                      << ",\"little_endian\":" << (e.little_endian ? "true" : "false")
                      << ",\"kind\":\"" << rtps_stream::toString(e.kind) << "\"}\n";
        } else {
            std::cout << "  " << rtps_stream::toString(e.kind)
                      << " @" << e.offset << " id=0x" << std::hex
                      << static_cast<unsigned>(e.id) << " flags=0x"
                      << static_cast<unsigned>(e.flags) << std::dec
                      << " length=" << e.length
                      << " end=" << e.end_offset
                      << " endian=" << (e.little_endian ? "LE" : "BE") << '\n';
        }
    }

    void on_control(const rtps_stream::ControlInfo& c) override {
        if (json_) {
            std::cout << "{\"type\":\"control\",\"kind\":\"" << rtps_stream::toString(c.kind)
                      << "\",\"reader\":\"" << hex(c.reader_id.data(), c.reader_id.size())
                      << "\",\"writer\":\"" << hex(c.writer_id.data(), c.writer_id.size())
                      << "\",\"first_sequence\":" << c.first_sequence
                      << ",\"second_sequence\":" << c.second_sequence
                      << ",\"count\":" << c.count;
            if (c.timestamp_present) {
                std::cout << ",\"timestamp_seconds\":" << c.timestamp_seconds
                          << ",\"timestamp_fraction\":" << c.timestamp_fraction;
            }
            if (c.kind == rtps_stream::SubmessageKind::InfoDst) {
                std::cout << ",\"guid_prefix\":\""
                          << hex(c.guid_prefix.data(), c.guid_prefix.size()) << '"';
            }
            if (c.kind == rtps_stream::SubmessageKind::AckNack) {
                std::cout << ",\"bitmap_base\":" << c.first_sequence
                          << ",\"bitmap_num_bits\":" << c.bitmap_num_bits
                          << ",\"bitmap\":\"" << hex(c.bitmap_data, c.bitmap_size) << '"';
            }
            std::cout << "}\n";
        } else {
            if (c.kind == rtps_stream::SubmessageKind::AckNack ||
                c.kind == rtps_stream::SubmessageKind::Heartbeat ||
                c.kind == rtps_stream::SubmessageKind::Gap) {
                std::cout << "    reader=" << hex(c.reader_id.data(), c.reader_id.size())
                          << " writer=" << hex(c.writer_id.data(), c.writer_id.size());
            }
            if (c.kind == rtps_stream::SubmessageKind::Heartbeat ||
                c.kind == rtps_stream::SubmessageKind::Gap) {
                std::cout << " range=[" << c.first_sequence << ',' << c.second_sequence << ']';
            }
            if (c.kind == rtps_stream::SubmessageKind::Heartbeat ||
                c.kind == rtps_stream::SubmessageKind::AckNack) {
                std::cout << " count=" << c.count;
            }
            if (c.kind == rtps_stream::SubmessageKind::InfoTs) {
                std::cout << " timestampNtpSeconds=" << c.timestamp_seconds
                          << " fraction2^-32=" << c.timestamp_fraction;
            }
            if (c.kind == rtps_stream::SubmessageKind::InfoDst) {
                std::cout << " guidPrefix=" << hex(c.guid_prefix.data(), c.guid_prefix.size());
            }
            if (c.kind == rtps_stream::SubmessageKind::AckNack) {
                std::cout << " bitmapBase=" << c.first_sequence
                          << " numBits=" << c.bitmap_num_bits
                          << " bitmap=" << hex(c.bitmap_data, c.bitmap_size);
            }
            std::cout << '\n';
        }
    }

    void on_data_start(const rtps_stream::DataInfo& d) override {
        if (json_) {
            std::cout << "{\"type\":\"data\",\"kind\":\"" << rtps_stream::toString(d.kind)
                      << "\",\"offset\":" << d.submessage_offset
                      << ",\"flags\":" << static_cast<unsigned>(d.flags)
                      << ",\"extra_flags\":" << d.extra_flags
                      << ",\"octets_to_inline_qos\":" << d.octets_to_inline_qos
                      << ",\"reader\":\"" << hex(d.reader_id.data(), d.reader_id.size())
                      << "\",\"writer\":\"" << hex(d.writer_id.data(), d.writer_id.size())
                      << "\",\"writer_sequence_number\":" << d.writer_sequence_number
                      << ",\"inline_qos\":" << (d.inline_qos_present ? "true" : "false")
                      << ",\"payload_flag\":" << (d.payload_flag ? "true" : "false")
                      << ",\"key_flag\":" << (d.key_flag ? "true" : "false")
                      << ",\"qos_boundary_offset\":" << d.qos_boundary_offset
                      << ",\"fragment_starting_number\":" << d.fragment_starting_number
                      << ",\"fragments_in_submessage\":" << d.fragments_in_submessage
                      << ",\"fragment_size\":" << d.fragment_size
                      << ",\"sample_size\":" << d.sample_size << "}\n";
        } else {
            std::cout << "    DATA fields reader=" << hex(d.reader_id.data(), d.reader_id.size())
                      << " writer=" << hex(d.writer_id.data(), d.writer_id.size())
                      << " SN=" << d.writer_sequence_number
                      << " qosDist=" << d.octets_to_inline_qos;
            if (d.inline_qos_present) {
                std::cout << " inlineQos";
            }
            if (d.kind == rtps_stream::SubmessageKind::DataFrag) {
                std::cout << " fragStart=" << d.fragment_starting_number
                          << " fragCount=" << d.fragments_in_submessage
                          << " fragSize=" << d.fragment_size
                          << " sampleSize=" << d.sample_size;
            }
            std::cout << '\n';
        }
    }

    void on_parameter(const rtps_stream::ParameterEvent& p) override {
        if (json_) {
            std::cout << "{\"type\":\"parameter\",\"offset\":" << p.offset
                      << ",\"value_offset\":" << p.value_offset << ",\"id\":" << p.id
                      << ",\"length\":" << p.length
                      << ",\"sentinel\":" << (p.sentinel ? "true" : "false")
                      << ",\"pad\":" << (p.pad ? "true" : "false") << "}\n";
        } else {
            std::cout << "      PARAM id=0x" << std::hex << p.id << std::dec
                      << " length=" << p.length << " @offset=" << p.offset
                      << (p.sentinel ? " [sentinel]" : "")
                      << (p.pad ? " [pad]" : "") << '\n';
        }
    }

    void on_payload_start(const rtps_stream::PayloadInfo& p) override {
        if (json_) {
            std::cout << "{\"type\":\"payload\",\"offset\":" << p.offset
                      << ",\"length\":" << p.length
                      << ",\"data_fragment\":" << (p.is_data_fragment ? "true" : "false")
                      << "}\n";
        } else {
            std::cout << "      PAYLOAD stream @" << p.offset << " bytes=" << p.length
                      << (p.is_data_fragment ? " (DATA_FRAG)" : "") << '\n';
        }
    }

    void on_submessage_end(const rtps_stream::SubmessageEndEvent& e) override {
        if (!json_) {
            std::cout << "  END @" << e.end_offset << '\n';
        }
    }

    void on_error(const rtps_stream::DecodeError& e) override {
        if (json_) {
            std::cout << "{\"type\":\"error\",\"code\":\"" << rtps_stream::toString(e.code)
                      << "\",\"offset\":" << e.offset << ",\"end_offset\":" << e.end_offset
                      << ",\"expected\":" << e.expected << ",\"actual\":" << e.actual
                      << ",\"message\":\"" << jsonEscape(e.message) << "\"}\n";
        } else {
            std::cerr << "ERROR " << rtps_stream::toString(e.code) << " @offset=" << e.offset
                      << " end=" << e.end_offset << " expected=" << e.expected
                      << " actual=" << e.actual << ' ' << e.message << '\n';
        }
    }

    void on_recovery(const rtps_stream::RecoveryEvent& e) override {
        if (json_) {
            std::cout << "{\"type\":\"recovery\",\"magic_offset\":" << e.magic_offset
                      << ",\"previous_error_offset\":" << e.previous_error_offset
                      << ",\"recovery_index\":" << e.recovery_index << "}\n";
        } else {
            std::cerr << "RECOVERY at RTPS magic offset=" << e.magic_offset
                      << " after error offset=" << e.previous_error_offset << '\n';
        }
    }

    void printReport(const rtps_stream::FinishReport& r) const {
        if (json_) {
            std::cout << "{\"type\":\"report\",\"status\":\"" << rtps_stream::toString(r.status)
                      << "\",\"total_bytes\":" << r.total_bytes
                      << ",\"frames\":" << r.frame_count
                      << ",\"submessages\":" << r.submessage_count
                      << ",\"parameters\":" << r.parameter_count
                      << ",\"parameter_bytes\":" << r.parameter_bytes
                      << ",\"payload_bytes\":" << r.payload_bytes
                      << ",\"skipped_bytes\":" << r.skipped_bytes
                      << ",\"errors\":" << r.error_count
                      << ",\"recoveries\":" << r.recovery_count << "}\n";
        } else {
            std::cerr << "report status=" << rtps_stream::toString(r.status)
                      << " bytes=" << r.total_bytes << " frames=" << r.frame_count
                      << " submessages=" << r.submessage_count
                      << " parameters=" << r.parameter_count
                      << " payloadBytes=" << r.payload_bytes
                      << " skippedBytes=" << r.skipped_bytes
                      << " errors=" << r.error_count
                      << " recoveries=" << r.recovery_count << '\n';
        }
    }

private:
    bool json_;
};

void printUsage(const char* program) {
    std::cerr << "Usage: " << program << " [--json] [file]\n"
              << "Reads an RTPS 2.5 byte stream from file or standard input.\n";
}

}  // namespace

int main(int argc, char** argv) {
    bool json_output = false;
    const char* path = nullptr;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--json") {
            json_output = true;
        } else if (argument == "-h" || argument == "--help") {
            printUsage(argv[0]);
            return 0;
        } else if (argument == "-") {
            path = nullptr;
        } else if (path == nullptr) {
            path = argv[i];
        } else {
            printUsage(argv[0]);
            return 2;
        }
    }

    std::ifstream file;
    std::istream* input = &std::cin;
    if (path != nullptr) {
        file.open(path, std::ios::binary);
        if (!file) {
            std::cerr << "cannot open input file: " << path << '\n';
            return 1;
        }
        input = &file;
    }

    DumpHandler handler(json_output);
    rtps_stream::Decoder decoder(handler);
    std::vector<std::byte> buffer(64U * 1024U);

    while (*input) {
        input->read(reinterpret_cast<char*>(buffer.data()),
                    static_cast<std::streamsize>(buffer.size()));
        const std::size_t count = static_cast<std::size_t>(input->gcount());
        if (count != 0) {
            decoder.feed(std::span<const std::byte>(buffer.data(), count));
        }
        if (input->bad()) {
            std::cerr << "input read error\n";
            return 1;
        }
        if (!*input) {
            break;
        }
    }

    const rtps_stream::FinishReport report = decoder.finish();
    handler.printReport(report);

    if (report.status == rtps_stream::FinishStatus::Complete ||
        report.status == rtps_stream::FinishStatus::EmptyFrame ||
        report.status == rtps_stream::FinishStatus::EmptyStream) {
        return 0;
    }
    return 2;
}
