// test_lua54.cpp - Self-contained test runner (no external test framework).
//
// Coverage:
//  * varint encoder/decoder edge cases and overflow rejection;
//  * every scenario in lua54_corpus_scenarios.hpp asserted in memory;
//  * the shipped tests/corpus files + manifest.tsv verified from disk;
//  * public API overloads and policy knobs.

#include "lua_chunk_guard/lua54_inspect.hpp"
#include "lua54_corpus_scenarios.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef LUA54_CORPUS_DIR
#define LUA54_CORPUS_DIR "tests/corpus"
#endif

namespace {

using namespace lua54test;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* expr, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::printf("  CHECK FAILED %s:%d: %s\n", file, line, expr);
    }
}

#define CHECK(cond) check(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

std::vector<std::uint8_t> readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::streamsize size = f.tellg();
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    f.seekg(0);
    if (size > 0) f.read(reinterpret_cast<char*>(data.data()), size);
    return data;
}

bool reportHasCode(const lua_chunk_guard::LuaChunkReport& report,
                   const std::string& name) {
    for (const auto& f : report.findings) {
        if (f.code_name == name) return true;
    }
    return false;
}

void assertCase(const lua54test::CorpusCase& tc, const char* context) {
    lua_chunk_guard::LuaChunkReport report =
        lua_chunk_guard::inspect_lua54_chunk(tc.bytes);
    if (report.accepted != tc.expectAccepted) {
        std::printf("  [%s] %s: expected %s but report accepted=%d with %zu "
                    "findings\n",
                    context, tc.file.c_str(),
                    tc.expectAccepted ? "accept" : "reject",
                    report.accepted ? 1 : 0, report.findings.size());
        for (const auto& f : report.findings) {
            std::printf("      %s: %s\n", f.code_name.c_str(),
                        f.message.c_str());
        }
        ++g_failures;
        ++g_checks;
        return;
    }
    ++g_checks;
    if (!tc.expectAccepted) {
        for (const std::string& code : tc.codes) {
            CHECK(reportHasCode(report, code));
        }
    }
}

void testVarint() {
    std::printf("[test] varint codec\n");
    const std::uint64_t values[] = {0, 1, 127, 128, 129, 16383, 16384,
                                    1u << 28, 1ull << 32, 1ull << 56,
                                    std::numeric_limits<std::uint64_t>::max()};
    for (std::uint64_t value : values) {
        lua54test::ByteWriter w;
        w.varu(value);
        std::uint64_t decoded = 0;
        std::size_t consumed =
            lua_chunk_guard::decode_lua54_varint(w.bytes.data(),
                                                w.bytes.size(), decoded);
        CHECK(consumed == w.bytes.size());
        CHECK(decoded == value);
    }

    // Exact upstream-style bytes for 128: MSB group 0x01 then 0x80.
    {
        const std::uint8_t raw[] = {0x01, 0x80};
        std::uint64_t v = 0;
        CHECK(lua_chunk_guard::decode_lua54_varint(raw, sizeof(raw), v) == 2);
        CHECK(v == 128);
    }
    // 0 encodes as the single terminator byte 0x80.
    {
        const std::uint8_t raw[] = {0x80};
        std::uint64_t v = 12345;
        CHECK(lua_chunk_guard::decode_lua54_varint(raw, sizeof(raw), v) == 1);
        CHECK(v == 0);
    }
    // Truncated continuation.
    {
        const std::uint8_t raw[] = {0x01, 0x01};
        std::uint64_t v = 0;
        CHECK(lua_chunk_guard::decode_lua54_varint(raw, sizeof(raw), v) == 0);
    }
    // Overflow: nine 0x7f groups followed by terminator 0x80.
    {
        std::uint8_t raw[10] = {0x7f, 0x7f, 0x7f, 0x7f, 0x7f,
                                0x7f, 0x7f, 0x7f, 0x7f, 0x80};
        std::uint64_t v = 0;
        CHECK(lua_chunk_guard::decode_lua54_varint(raw, sizeof(raw), v) == 0);
    }
    // Too long: 11 groups.
    {
        std::uint8_t raw[11];
        for (int i = 0; i < 10; ++i) raw[i] = 0x01;
        raw[10] = 0x80;
        std::uint64_t v = 0;
        CHECK(lua_chunk_guard::decode_lua54_varint(raw, sizeof(raw), v) == 0);
    }
    // Null pointer safety.
    std::uint64_t v = 0;
    CHECK(lua_chunk_guard::decode_lua54_varint(nullptr, 4, v) == 0);
}

void testScenariosInMemory() {
    std::printf("[test] corpus scenarios in memory\n");
    std::vector<lua54test::CorpusCase> cases = lua54test::buildCorpusCases();
    CHECK(cases.size() >= 30);
    int valid = 0;
    for (const auto& tc : cases) {
        if (tc.expectAccepted) ++valid;
        assertCase(tc, "memory");
    }
    std::printf("       %zu scenarios (%d valid)\n", cases.size(), valid);
}

void testCorpusOnDisk() {
    std::printf("[test] corpus files + manifest at %s\n", LUA54_CORPUS_DIR);
    std::string manifestPath = std::string(LUA54_CORPUS_DIR) + "/manifest.tsv";
    std::ifstream manifest(manifestPath);
    CHECK(manifest.is_open());
    if (!manifest) return;

    std::string line;
    int rows = 0;
    while (std::getline(manifest, line)) {
        if (line.empty()) continue;
        std::istringstream ss(line);
        std::string file, verdict, codes, desc;
        std::getline(ss, file, '\t');
        std::getline(ss, verdict, '\t');
        std::getline(ss, codes, '\t');
        std::getline(ss, desc, '\t');
        CHECK(!file.empty());
        std::string path = std::string(LUA54_CORPUS_DIR) + "/" + file;
        std::vector<std::uint8_t> bytes = readFile(path);
        CHECK(!bytes.empty());
        lua_chunk_guard::LuaChunkReport report =
            lua_chunk_guard::inspect_lua54_chunk(bytes);
        bool expectOk = (verdict == "ok");
        if (report.accepted != expectOk) {
            std::printf("  [disk] %s: expected %s, accepted=%d\n", file.c_str(),
                        verdict.c_str(), report.accepted ? 1 : 0);
            for (const auto& f : report.findings)
                std::printf("      %s: %s\n", f.code_name.c_str(),
                            f.message.c_str());
            ++g_failures;
        }
        ++g_checks;
        if (!expectOk && codes != "-") {
            std::istringstream cs(codes);
            std::string code;
            while (std::getline(cs, code, ',')) {
                CHECK(reportHasCode(report, code));
            }
        }
        ++rows;
    }
    CHECK(rows >= 30);
    std::printf("       %d manifest rows verified\n", rows);
}

void testApiAndPolicy() {
    std::printf("[test] public API overloads and policy\n");

    // Null / empty inputs must be rejected without crashing.
    {
        lua_chunk_guard::LuaChunkReport r1 =
            lua_chunk_guard::inspect_lua54_chunk(nullptr, 0);
        CHECK(!r1.accepted);
        CHECK(r1.has_code(lua_chunk_guard::LuaFindingCode::TruncatedChunk));
        std::vector<std::uint8_t> empty;
        lua_chunk_guard::LuaChunkReport r2 =
            lua_chunk_guard::inspect_lua54_chunk(empty);
        CHECK(!r2.accepted);
    }

    // Vector overload + global-scope exported name.
    {
        WChunk c;
        c.main = lua54test::minimalProto(2);
        std::vector<std::uint8_t> bytes = c.serialize();
        lua_chunk_guard::LuaChunkReport r = inspect_lua54_chunk(bytes);
        CHECK(r.accepted);
        CHECK(r.proto_count == 1);
        CHECK(r.instruction_count == 1);
    }

    // File API against the shipped corpus.
    {
        std::string okPath =
            std::string(LUA54_CORPUS_DIR) + "/valid_minimal.luac";
        lua_chunk_guard::LuaChunkReport ok =
            lua_chunk_guard::inspect_lua54_file(okPath);
        CHECK(ok.accepted);
        std::string badPath =
            std::string(LUA54_CORPUS_DIR) + "/tamper_bad_signature.luac";
        lua_chunk_guard::LuaChunkReport bad =
            lua_chunk_guard::inspect_lua54_file(badPath);
        CHECK(!bad.accepted);
        CHECK(bad.has_code(lua_chunk_guard::LuaFindingCode::BadSignature));
        lua_chunk_guard::LuaChunkReport missing =
            lua_chunk_guard::inspect_lua54_file(
                std::string(LUA54_CORPUS_DIR) + "/does_not_exist.luac");
        CHECK(!missing.accepted);
        CHECK(missing.has_code(lua_chunk_guard::LuaFindingCode::FileReadError));
    }

    // Depth policy tightens the default.
    {
        WChunk c;
        c.main = lua54test::buildDeepChain(10);
        c.main.upvalues = {lua54test::envUp()};
        c.main.maxstacksize = 2;
        c.main.code = {lua54test::encABC(lua54test::OP_RETURN0, 0)};
        lua_chunk_guard::LuaChunkPolicy policy;
        policy.max_proto_depth = 3;
        lua_chunk_guard::LuaChunkReport r =
            lua_chunk_guard::inspect_lua54_chunk(c.serialize(), policy);
        CHECK(!r.accepted);
        CHECK(r.has_code(lua_chunk_guard::LuaFindingCode::ProtoDepthLimit));
    }

    // Disabling the terminator rule accepts a chunk ending in MOVE.
    {
        WChunk c;
        WProto& m = c.main;
        m.maxstacksize = 2;
        m.upvalues = {lua54test::envUp()};
        m.code = {lua54test::encABC(lua54test::OP_MOVE, 0, 0, 0)};
        lua_chunk_guard::LuaChunkPolicy strict;
        strict.require_return_terminator = true;
        lua_chunk_guard::LuaChunkReport rStrict =
            lua_chunk_guard::inspect_lua54_chunk(c.serialize(), strict);
        CHECK(!rStrict.accepted);
        CHECK(rStrict.has_code(
            lua_chunk_guard::LuaFindingCode::MissingReturnTerminator));
        lua_chunk_guard::LuaChunkPolicy relaxed;
        relaxed.require_return_terminator = false;
        lua_chunk_guard::LuaChunkReport rRelaxed =
            lua_chunk_guard::inspect_lua54_chunk(c.serialize(), relaxed);
        CHECK(rRelaxed.accepted);
    }

    // Direct byte mutation: swap LUAC_INT endianness in a valid chunk.
    {
        WChunk base;
        base.main = lua54test::minimalProto(2);
        std::vector<std::uint8_t> bytes = base.serialize();
        std::vector<std::uint8_t> swapped =
            lua54test::tamperLuacIntEndian(bytes);
        lua_chunk_guard::LuaChunkReport r =
            lua_chunk_guard::inspect_lua54_chunk(swapped);
        CHECK(!r.accepted);
        CHECK(r.has_code(lua_chunk_guard::LuaFindingCode::BadLuacInt));
    }

    // Direct byte mutation: byte-swap a MOVE instruction word whose top byte
    // is B>>1 = 100; after the swap the low opcode becomes 100 -> undefined.
    // For the default writer layout the first main code word starts at offset
    // 57 (31 header + 1 top byte + 13 source field + 8 line ints + 3 proto
    // bytes + 1 code-count varint).
    {
        WChunk base;
        WProto& m = base.main;
        m.maxstacksize = 250;  // B=200 is a legal register in the original.
        m.upvalues = {lua54test::envUp()};
        m.code = {lua54test::encABC(lua54test::OP_MOVE, 0, 200, 0),
                  lua54test::encABC(lua54test::OP_RETURN0, 0)};
        std::vector<std::uint8_t> bytes = base.serialize();
        lua54test::byteSwapWords(bytes, 57, 1);
        lua_chunk_guard::LuaChunkReport r =
            lua_chunk_guard::inspect_lua54_chunk(bytes);
        CHECK(!r.accepted);
        CHECK(r.has_code(lua_chunk_guard::LuaFindingCode::UndefinedOpcode));
    }
}

} // namespace

int main() {
    std::printf("== lua_chunk_guard test suite ==\n");
    testVarint();
    testScenariosInMemory();
    testCorpusOnDisk();
    testApiAndPolicy();
    std::printf("== %d checks, %d failures ==\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
