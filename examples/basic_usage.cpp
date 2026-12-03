// basic_usage.cpp - Minimal host-side integration example.
//
// A script host calls inspect_lua54_chunk() (or inspect_lua54_file()) before
// handing the bytes to lua_load / luaU_undump. A non-accepted report means
// the chunk must be rejected and never reach the Lua VM.

#include "lua_chunk_guard/lua54_inspect.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: basic_usage <chunk.luac>\n";
        return 2;
    }

    lua_chunk_guard::LuaChunkPolicy policy;  // Defaults are VM-safe.
    lua_chunk_guard::LuaChunkReport report =
        lua_chunk_guard::inspect_lua54_file(argv[1], policy);

    std::cout << "chunk: " << argv[1] << '\n';
    std::cout << "accepted: " << (report.accepted ? "yes" : "no") << '\n';
    std::cout << "protos=" << report.proto_count
              << " instructions=" << report.instruction_count
              << " constants=" << report.constant_count << '\n';

    for (const lua_chunk_guard::LuaChunkFinding& finding : report.findings) {
        std::cerr << "  [" << finding.code_name << "]"
                  << " proto=" << finding.proto_id
                  << " pc=" << finding.pc
                  << " offset=" << finding.offset
                  << " " << finding.message << '\n';
    }
    return report.accepted ? 0 : 1;
}
