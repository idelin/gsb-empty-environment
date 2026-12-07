#include <adfs/audit.hpp>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string read_file(const std::string& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) {
        return {};
    }
    const std::streamsize size = stream.tellg();
    if (size < 0) {
        return {};
    }
    std::string contents(static_cast<std::size_t>(size), '\0');
    stream.seekg(0, std::ios::beg);
    if (!stream.read(contents.data(), size)) {
        return {};
    }
    return contents;
}

std::string json_escape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size() + 8);
    for (char character : value) {
        switch (character) {
            case '"': escaped += "\\\""; break;
            case '\\': escaped += "\\\\"; break;
            case '\n': escaped += "\\n"; break;
            case '\r': escaped += "\\r"; break;
            case '\t': escaped += "\\t"; break;
            default:
                if (static_cast<unsigned char>(character) < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x",
                                  static_cast<unsigned char>(character));
                    escaped += buffer;
                } else {
                    escaped.push_back(character);
                }
        }
    }
    return escaped;
}

void print_text(const adfs::AuditResult& result) {
    std::cout << "ADFS FileCore E/F audit\n";
    std::cout << "image readable: " << (result.image_readable ? "yes" : "no") << '\n';
    std::cout << "zones: " << result.zones.size()
              << " fragments: " << result.fragments.size()
              << " directories: " << result.directories.size() << '\n';
    std::cout << "defects: " << result.defects.size() << '\n';
    for (const adfs::Defect& defect : result.defects) {
        std::cout << '[' << defect.code_name << "] severity=";
        switch (defect.severity) {
            case adfs::Severity::Info: std::cout << "info"; break;
            case adfs::Severity::Low: std::cout << "low"; break;
            case adfs::Severity::Medium: std::cout << "medium"; break;
            case adfs::Severity::High: std::cout << "high"; break;
            case adfs::Severity::Critical: std::cout << "critical"; break;
        }
        std::cout << " offset=0x" << std::hex << defect.offset << std::dec;
        if (defect.zone != adfs::kUnknownIndex) {
            std::cout << " zone=" << defect.zone;
        }
        if (defect.fragment != adfs::kUnknownIndex) {
            std::cout << " fragment=" << defect.fragment;
        }
        if (!defect.path.empty()) {
            std::cout << " path=" << defect.path;
        }
        std::cout << '\n' << "  " << defect.message << '\n';
    }
}

void print_json(const adfs::AuditResult& result) {
    auto optional_uint = [](std::uint32_t value) -> std::string {
        return value == adfs::kUnknownIndex ? "null" : std::to_string(value);
    };
    std::cout << "{\"defects\":[";
    for (std::size_t index = 0; index < result.defects.size(); ++index) {
        const adfs::Defect& defect = result.defects[index];
        if (index != 0) {
            std::cout << ',';
        }
        std::cout << "{\"code\":\"" << json_escape(defect.code_name)
                  << "\",\"message\":\"" << json_escape(defect.message)
                  << "\",\"offset\":" << defect.offset
                  << ",\"zone\":" << optional_uint(defect.zone)
                  << ",\"fragment\":" << optional_uint(defect.fragment)
                  << ",\"path\":\"" << json_escape(defect.path) << "\"}";
    }
    std::cout << "]}\n";
}

} // namespace

int main(int argc, char** argv) {
    bool json_output = false;
    bool fail_on_defect = false;
    std::string image_path;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--json") {
            json_output = true;
        } else if (argument == "--fail-on-defect") {
            fail_on_defect = true;
        } else if (argument == "-h" || argument == "--help") {
            std::cout << "Usage: adfs_audit_cli [--json] [--fail-on-defect] IMAGE\n";
            return 0;
        } else if (image_path.empty()) {
            image_path = argument;
        } else {
            std::cerr << "Unexpected argument: " << argument << '\n';
            return 2;
        }
    }

    if (image_path.empty()) {
        std::cerr << "Missing image path. Usage: adfs_audit_cli IMAGE\n";
        return 2;
    }

    const std::string bytes = read_file(image_path);
    if (bytes.empty()) {
        std::cerr << "Unable to read image: " << image_path << '\n';
        return 2;
    }

    const std::vector<std::uint8_t> image(bytes.begin(), bytes.end());
    const adfs::AuditResult result = adfs::audit_image(image);
    if (json_output) {
        print_json(result);
    } else {
        print_text(result);
    }

    if (fail_on_defect && !result.clean()) {
        return 1;
    }
    return 0;
}
