// lua54_inspect_cli.cpp - Command-line front end for the Lua 5.4 chunk
// validator. Exits 0 when every input chunk is accepted, 1 when at least one
// chunk is rejected or unreadable. Supports `--json` for machine parsing.

#include "lua_chunk_guard/lua54_inspect.hpp"

#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char ch : s) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x",
                                  static_cast<unsigned char>(ch));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
        }
    }
    return out;
}

void printText(const std::string& path,
               const lua_chunk_guard::LuaChunkReport& report) {
    std::cout << path << ": " << (report.accepted ? "ACCEPT" : "REJECT")
              << " (" << report.findings.size() << " finding(s), "
              << report.proto_count << " proto(s), "
              << report.instruction_count << " instruction(s))\n";
    for (const lua_chunk_guard::LuaChunkFinding& f : report.findings) {
        std::cout << "  [" << f.code_name << "]";
        if (f.proto_id >= 0) std::cout << " proto=" << f.proto_id;
        if (f.pc >= 0) std::cout << " pc=" << f.pc;
        std::cout << " offset=0x" << std::hex << f.offset << std::dec;
        std::cout << " " << f.message << '\n';
    }
}

void printJson(const std::string& path,
               const lua_chunk_guard::LuaChunkReport& report) {
    std::cout << "{\"file\":\"" << jsonEscape(path) << "\",\"accepted\":"
              << (report.accepted ? "true" : "false")
              << ",\"findings\":[";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        const auto& f = report.findings[i];
        if (i) std::cout << ',';
        std::cout << "{\"code\":\"" << f.code_name << "\",\"offset\":"
                  << f.offset << ",\"proto\":" << f.proto_id
                  << ",\"pc\":" << f.pc << ",\"message\":\""
                  << jsonEscape(f.message) << "\"}";
    }
    std::cout << "]}\n";
}

} // namespace

int main(int argc, char** argv) {
    bool json = false;
    std::vector<std::string> files;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--json") {
            json = true;
        } else if (arg == "--help" || arg == "-h") {
            std::cout
                << "Usage: lua54-inspect [--json] <chunk.luac> [more...]\n"
                << "Statically validate Lua 5.4 binary chunks before loading.\n"
                << "Exit code 0: all chunks accepted; 1: at least one rejected.\n";
            return 0;
        } else {
            files.push_back(arg);
        }
    }
    if (files.empty()) {
        std::cerr << "lua54-inspect: no input files (try --help)\n";
        return 2;
    }

    int rejected = 0;
    for (const std::string& path : files) {
        lua_chunk_guard::LuaChunkReport report =
            lua_chunk_guard::inspect_lua54_file(path);
        if (json) printJson(path, report);
        else printText(path, report);
        if (!report.accepted) ++rejected;
    }
    return rejected == 0 ? 0 : 1;
}
