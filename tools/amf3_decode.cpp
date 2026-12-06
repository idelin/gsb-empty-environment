// amf3_decode: small command-line front-end for the secure AMF3 parser.
//
// Usage:
//   amf3_decode <file.amf3> [--dialect streaming|adobe|auto]
//                          [--max-depth N] [--max-nodes N]
//                          [--max-members N] [--hostile]
//   amf3_decode --hex <hex-bytes> [same options]
//   amf3_decode --help
//
// Exit codes: 0 = accepted and dumped; 2 = rejected by the security parser;
// 64 = bad invocation / unreadable input.

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "amf3/amf3.hpp"

namespace {

void printUsage(std::ostream& out) {
    out <<
        "amf3_decode - secure AMF3 decoder front-end\n"
        "Usage:\n"
        "  amf3_decode <file> [--dialect streaming|adobe|auto]\n"
        "                     [--max-depth N] [--max-nodes N] [--max-members N]\n"
        "                     [--max-traits N] [--hostile]\n"
        "  amf3_decode --hex <hex> [options...]\n"
        "  amf3_decode --help\n"
        "\n"
        "Default dialect: streaming (markers 0x00..0x11, Dictionary=0x11).\n";
}

bool readFile(const std::string& path, std::vector<std::uint8_t>& out) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return false;
    stream.seekg(0, std::ios::end);
    const std::streamoff length = stream.tellg();
    if (length < 0) return false;
    stream.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(length));
    if (length > 0) {
        stream.read(reinterpret_cast<char*>(out.data()), length);
        if (!stream) return false;
    }
    return true;
}

bool parseDialect(const std::string& name, amf3::Dialect& dialect) {
    if (name == "streaming") { dialect = amf3::Dialect::Streaming; return true; }
    if (name == "adobe" || name == "adobe-classic" || name == "classic") {
        dialect = amf3::Dialect::AdobeClassic;
        return true;
    }
    if (name == "auto") { dialect = amf3::Dialect::Auto; return true; }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    std::string inputPath;
    std::string hexInput;
    bool useHex = false;
    amf3::ParseOptions options;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto needValue = [&](const char* flag) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "error: " << flag << " requires a value\n";
                std::exit(64);
            }
            return std::string(argv[++i]);
        };

        if (argument == "--help" || argument == "-h") {
            printUsage(std::cout);
            return 0;
        } else if (argument == "--hex") {
            useHex = true;
            hexInput = needValue("--hex");
        } else if (argument == "--dialect") {
            const std::string value = needValue("--dialect");
            if (!parseDialect(value, options.dialect)) {
                std::cerr << "error: unknown dialect '" << value
                          << "' (expected streaming|adobe|auto)\n";
                return 64;
            }
        } else if (argument == "--max-depth") {
            options.maxDepth = static_cast<std::size_t>(std::stoull(needValue("--max-depth")));
        } else if (argument == "--max-nodes") {
            options.maxNodes = static_cast<std::size_t>(std::stoull(needValue("--max-nodes")));
        } else if (argument == "--max-members") {
            options.maxContainerMembers =
                static_cast<std::size_t>(std::stoull(needValue("--max-members")));
        } else if (argument == "--max-traits") {
            options.maxTraitMembers =
                static_cast<std::size_t>(std::stoull(needValue("--max-traits")));
        } else if (argument == "--hostile") {
            options = amf3::ParseOptions::hostile();
        } else if (!argument.empty() && argument[0] == '-') {
            std::cerr << "error: unknown option '" << argument << "'\n";
            printUsage(std::cerr);
            return 64;
        } else {
            inputPath = argument;
        }
    }

    std::vector<std::uint8_t> bytes;
    if (useHex) {
        if (!amf3::hexDecode(hexInput, bytes)) {
            std::cerr << "error: malformed --hex payload\n";
            return 64;
        }
    } else if (!inputPath.empty()) {
        if (!readFile(inputPath, bytes)) {
            std::cerr << "error: cannot read input file '" << inputPath << "'\n";
            return 64;
        }
    } else {
        std::cerr << "error: no input specified (use a file path or --hex)\n";
        printUsage(std::cerr);
        return 64;
    }

    try {
        const amf3::Value value = amf3::parse(bytes, options);
        std::cout << "ACCEPTED dialect=";
        switch (options.dialect) {
            case amf3::Dialect::Streaming: std::cout << "streaming"; break;
            case amf3::Dialect::AdobeClassic: std::cout << "adobe-classic"; break;
            case amf3::Dialect::Auto: std::cout << "auto"; break;
        }
        std::cout << " bytes=" << bytes.size() << "\n";
        std::string rendered = amf3::dumpValue(value);
        if (rendered.empty() || rendered.back() != '\n') {
            rendered.push_back('\n');
        }
        std::cout << rendered;
        return 0;
    } catch (const amf3::Amf3Error& error) {
        std::cerr << "REJECTED [" << amf3::errorCodeName(error.code()) << "] "
                  << "offset=" << error.offset() << " " << error.what() << "\n";
        return 2;
    } catch (const std::exception& exception) {
        std::cerr << "REJECTED [InternalError] " << exception.what() << "\n";
        return 2;
    }
}
