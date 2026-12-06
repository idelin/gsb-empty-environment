#include "dxbc/dxbc_safety.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

std::uint32_t fourcc(char a, char b, char c, char d) {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8u) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16u) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24u);
}

void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset + 0] = static_cast<std::uint8_t>(value);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8u);
    bytes[offset + 2] = static_cast<std::uint8_t>(value >> 16u);
    bytes[offset + 3] = static_cast<std::uint8_t>(value >> 24u);
}

std::uint32_t get_u32(const Bytes& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset + 0]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8u) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16u) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24u);
}

void append_u32(Bytes& bytes, std::uint32_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8u));
    bytes.push_back(static_cast<std::uint8_t>(value >> 16u));
    bytes.push_back(static_cast<std::uint8_t>(value >> 24u));
}

void append_string(Bytes& bytes, const std::string& text) {
    bytes.insert(bytes.end(), text.begin(), text.end());
    bytes.push_back(0);
}

void align4(Bytes& bytes) {
    while ((bytes.size() & 3u) != 0) {
        bytes.push_back(0);
    }
}

struct ChunkSpec {
    std::uint32_t fourcc;
    Bytes payload;
};

struct BuiltContainer {
    Bytes bytes;
    std::vector<std::uint32_t> chunk_offsets;
};

BuiltContainer build_container(const std::vector<ChunkSpec>& chunks) {
    BuiltContainer result;
    const std::uint32_t total_table = 32u + static_cast<std::uint32_t>(chunks.size() * 4u);
    result.bytes.resize(total_table, 0);
    result.bytes[0] = 'D';
    result.bytes[1] = 'X';
    result.bytes[2] = 'B';
    result.bytes[3] = 'C';
    put_u32(result.bytes, 20, 1u);
    put_u32(result.bytes, 28, static_cast<std::uint32_t>(chunks.size()));

    for (std::size_t i = 0; i < chunks.size(); ++i) {
        align4(result.bytes);
        const std::uint32_t offset = static_cast<std::uint32_t>(result.bytes.size());
        result.chunk_offsets.push_back(offset);
        put_u32(result.bytes, 32u + static_cast<std::uint32_t>(i) * 4u, offset);
        append_u32(result.bytes, chunks[i].fourcc);
        append_u32(result.bytes, static_cast<std::uint32_t>(chunks[i].payload.size()));
        result.bytes.insert(result.bytes.end(), chunks[i].payload.begin(),
                            chunks[i].payload.end());
    }
    align4(result.bytes);
    put_u32(result.bytes, 24, static_cast<std::uint32_t>(result.bytes.size()));
    return result;
}

std::uint32_t operand_token(std::uint8_t type, std::uint8_t dimensions,
                            std::uint8_t rep0 = 0, std::uint8_t rep1 = 0,
                            std::uint8_t rep2 = 0) {
    std::uint32_t token = (static_cast<std::uint32_t>(type) << 12u) |
                          (static_cast<std::uint32_t>(dimensions) << 20u);
    if (dimensions >= 1) {
        token |= static_cast<std::uint32_t>(rep0) << 22u;
    }
    if (dimensions >= 2) {
        token |= static_cast<std::uint32_t>(rep1) << 25u;
    }
    if (dimensions >= 3) {
        token |= static_cast<std::uint32_t>(rep2) << 28u;
    }
    return token;
}

struct OperandWords {
    std::uint32_t token;
    std::uint32_t index0;
    std::uint32_t index1;
};

OperandWords temp_operand(std::uint32_t index) {
    return OperandWords{operand_token(0, 1), index, 0};
}

OperandWords cb_operand(std::uint32_t slot, std::uint32_t offset) {
    return OperandWords{operand_token(8, 2), slot, offset};
}

void append_operand(std::vector<std::uint32_t>& words, const OperandWords& operand) {
    words.push_back(operand.token);
    words.push_back(operand.index0);
    if (((operand.token >> 20u) & 0x3u) >= 2) {
        words.push_back(operand.index1);
    }
}

std::uint32_t instruction(std::uint32_t opcode, std::uint32_t payload_words) {
    return opcode | ((payload_words + 1u) << 24u);
}

std::uint32_t dcl_temps(std::uint32_t count) {
    return instruction(104u, 1u);
}

Bytes make_rdef(bool valid_creator) {
    Bytes payload;
    for (std::uint32_t i = 0; i < 7u; ++i) {
        append_u32(payload, 0);
    }
    // header: cb count, cb offset, resource count, resource offset,
    // target, flags, creator offset
    put_u32(payload, 0, 1u);
    put_u32(payload, 4, 28u);
    put_u32(payload, 8, 0u);
    put_u32(payload, 12, 0u);
    put_u32(payload, 16, 0x00000500u);
    put_u32(payload, 20, 0u);

    std::vector<std::uint32_t> cb_descriptor = {
        52u, // name offset
        0u,  // variable count
        0u,  // variable table offset
        16u, // size in bytes
        0u,  // flags
        0u,  // type
    };
    for (std::uint32_t value : cb_descriptor) {
        append_u32(payload, value);
    }
    append_string(payload, "$Globals");
    const std::uint32_t creator_offset = static_cast<std::uint32_t>(payload.size());
    put_u32(payload, 24, valid_creator ? creator_offset : 0xFFFFFF00u);
    append_string(payload, "dxbc-safety-test");
    align4(payload);
    return payload;
}

Bytes make_signature(const std::string& semantic) {
    Bytes payload;
    append_u32(payload, 1u);
    append_u32(payload, 28u); // element name offset
    append_u32(payload, 0u);  // semantic index
    append_u32(payload, 0u);  // system value type
    append_u32(payload, 3u);  // component type (float32)
    append_u32(payload, 0u);  // register
    append_u32(payload, 0x00000f0fu); // xyzw write/read masks
    append_string(payload, semantic);
    align4(payload);
    return payload;
}

std::vector<std::uint32_t> make_valid_shader_words() {
    std::vector<std::uint32_t> words;
    words.push_back(0x00000500u); // ps_5_0
    words.push_back(0u);          // length, filled at the end

    words.push_back(dcl_temps(2u));
    words.push_back(2u);

    // dcl_constant_buffer cb0[16]
    words.push_back(instruction(89u, 3u));
    words.push_back(operand_token(8u, 2u));
    words.push_back(0u);
    words.push_back(16u);

    // mov r0, r1
    words.push_back(instruction(54u, 4u));
    append_operand(words, temp_operand(0u));
    append_operand(words, temp_operand(1u));

    // mov r0, cb0[4] (CB operands carry two index words)
    words.push_back(instruction(54u, 5u));
    append_operand(words, temp_operand(0u));
    append_operand(words, cb_operand(0u, 4u));

    // if r0 / else / endif
    words.push_back(instruction(31u, 2u));
    append_operand(words, temp_operand(0u));
    words.push_back(instruction(18u, 0u));
    words.push_back(instruction(21u, 0u));

    // loop / endloop
    words.push_back(instruction(48u, 0u));
    words.push_back(instruction(22u, 0u));

    // Empty custom-data block: descriptor token followed by its DWORD count.
    words.push_back(53u);
    words.push_back(2u);

    // switch r0 / endswitch
    words.push_back(instruction(76u, 2u));
    append_operand(words, temp_operand(0u));
    words.push_back(instruction(23u, 0u));

    words.push_back(instruction(62u, 0u)); // ret
    words[1] = static_cast<std::uint32_t>(words.size());
    return words;
}

Bytes words_to_bytes(const std::vector<std::uint32_t>& words) {
    Bytes bytes;
    bytes.reserve(words.size() * 4u);
    for (std::uint32_t word : words) {
        append_u32(bytes, word);
    }
    return bytes;
}

BuiltContainer make_valid_container() {
    std::vector<ChunkSpec> chunks;
    chunks.push_back(ChunkSpec{fourcc('R', 'D', 'E', 'F'), make_rdef(true)});
    chunks.push_back(ChunkSpec{fourcc('I', 'S', 'G', 'N'), make_signature("POSITION")});
    chunks.push_back(ChunkSpec{fourcc('O', 'S', 'G', 'N'), make_signature("SV_Target")});
    chunks.push_back(ChunkSpec{fourcc('S', 'H', 'E', 'X'),
                               words_to_bytes(make_valid_shader_words())});
    return build_container(chunks);
}

Bytes shader_container(const std::vector<std::uint32_t>& words) {
    std::vector<ChunkSpec> chunks;
    chunks.push_back(ChunkSpec{fourcc('S', 'H', 'D', 'R'), words_to_bytes(words)});
    return build_container(chunks).bytes;
}

int failures = 0;
int passes = 0;

void report_diagnostics(const dxbc::Result& result) {
    for (const dxbc::Diagnostic& diagnostic : result.diagnostics) {
        std::cerr << "    " << dxbc::to_string(diagnostic.code)
                  << " offset=" << diagnostic.offset
                  << " chunk=" << diagnostic.chunk_index
                  << " message=" << diagnostic.message << '\n';
    }
}

void expect_valid(const char* name, const Bytes& bytes) {
    const dxbc::Result result = dxbc::check(bytes);
    if (!result.ok() || !result.diagnostics.empty()) {
        std::cerr << "FAIL: expected valid: " << name << '\n';
        report_diagnostics(result);
        ++failures;
        return;
    }
    ++passes;
}

void expect_error(const char* name, const Bytes& bytes, dxbc::ErrorCode expected) {
    const dxbc::Result result = dxbc::check(bytes);
    if (result.ok()) {
        std::cerr << "FAIL: expected " << dxbc::to_string(expected)
                  << " but input was accepted: " << name << '\n';
        ++failures;
        return;
    }
    if (result.diagnostics.empty() || result.diagnostics.front().code != expected) {
        std::cerr << "FAIL: expected " << dxbc::to_string(expected)
                  << " for: " << name << '\n';
        report_diagnostics(result);
        ++failures;
        return;
    }
    ++passes;
}

void test_container_and_chunk_tables() {
    const Bytes valid = make_valid_container().bytes;
    expect_valid("valid container with RDEF/ISGN/OSGN/SHEX", valid);
    expect_valid("valid SHDR shader chunk", shader_container(make_valid_shader_words()));

    Bytes mismatch = valid;
    put_u32(mismatch, 24, static_cast<std::uint32_t>(mismatch.size() - 1u));
    expect_error("total_size mismatch", mismatch, dxbc::ErrorCode::InvalidContainerSize);

    Bytes bad_magic = valid;
    bad_magic[0] = 'N';
    expect_error("bad DXBC magic", bad_magic, dxbc::ErrorCode::InvalidMagic);

    BuiltContainer overlap = make_valid_container();
    put_u32(overlap.bytes, 36, overlap.chunk_offsets[0]);
    expect_error("overlapping chunk intervals", overlap.bytes, dxbc::ErrorCode::ChunkOverlap);

    Bytes back_pointer = valid;
    put_u32(back_pointer, 32, 20u);
    expect_error("chunk points into header", back_pointer,
                 dxbc::ErrorCode::ChunkOffsetInHeader);

    Bytes unaligned_chunk = build_container(
        std::vector<ChunkSpec>{{fourcc('S', 'H', 'D', 'R'),
                                words_to_bytes(make_valid_shader_words())}}).bytes;
    const std::uint32_t valid_offset = get_u32(unaligned_chunk, 32);
    put_u32(unaligned_chunk, 32, valid_offset + 2u);
    expect_error("unaligned chunk offset", unaligned_chunk,
                 dxbc::ErrorCode::ChunkOffsetUnaligned);

    Bytes back_pointer_aligned = valid;
    put_u32(back_pointer_aligned, 32, 32u);
    expect_error("aligned chunk points into offset table", back_pointer_aligned,
                 dxbc::ErrorCode::ChunkOffsetInHeader);

    Bytes oversized_chunk = valid;
    const std::uint32_t first_chunk = get_u32(oversized_chunk, 32);
    put_u32(oversized_chunk, first_chunk + 4u, 0xFFFFFFF0u);
    expect_error("chunk size extends beyond container", oversized_chunk,
                 dxbc::ErrorCode::ChunkOutOfBounds);

    dxbc::Options huge_count_options;
    huge_count_options.max_chunk_count = 0xFFFFFFFFu;
    Bytes huge_count = valid;
    put_u32(huge_count, 28, 0xFFFFFFFFu);
    const dxbc::Result huge_count_result = dxbc::check(huge_count, huge_count_options);
    if (!huge_count_result.ok() && !huge_count_result.diagnostics.empty() &&
        huge_count_result.diagnostics.front().code == dxbc::ErrorCode::ChunkTableOutOfBounds) {
        ++passes;
    } else {
        std::cerr << "FAIL: offset-table multiplication/bounds check\n";
        report_diagnostics(huge_count_result);
        ++failures;
    }
}

void test_reflection_and_signatures() {
    std::vector<ChunkSpec> chunks;
    chunks.push_back(ChunkSpec{fourcc('R', 'D', 'E', 'F'), make_rdef(false)});
    chunks.push_back(ChunkSpec{fourcc('S', 'H', 'D', 'R'),
                               words_to_bytes(make_valid_shader_words())});
    expect_error("RDEF creator string points outside payload",
                 build_container(chunks).bytes, dxbc::ErrorCode::RdefOffsetOutOfBounds);

    Bytes bad_signature = make_signature("POSITION");
    put_u32(bad_signature, 0, 0x10000000u);
    std::vector<ChunkSpec> signature_chunks;
    signature_chunks.push_back(ChunkSpec{fourcc('I', 'S', 'G', 'N'), bad_signature});
    expect_error("signature element table overflows payload",
                 build_container(signature_chunks).bytes,
                 dxbc::ErrorCode::SignatureElementOutOfBounds);

    expect_error("container without a shader chunk",
                 build_container({ChunkSpec{fourcc('R', 'D', 'E', 'F'), make_rdef(true)}}).bytes,
                 dxbc::ErrorCode::MissingShaderChunk);
}

void test_shader_decoder() {
    std::vector<std::uint32_t> zero_length;
    zero_length.push_back(0x00000500u);
    zero_length.push_back(3u);
    zero_length.push_back(0u);
    expect_error("zero-length instruction", shader_container(zero_length),
                 dxbc::ErrorCode::InstructionLengthZero);

    std::vector<std::uint32_t> truncated;
    truncated.push_back(0x00000500u);
    truncated.push_back(3u);
    truncated.push_back((5u << 24u) | 54u);
    expect_error("instruction length exceeds shader stream", shader_container(truncated),
                 dxbc::ErrorCode::InstructionTruncated);

    std::vector<std::uint32_t> extended_chain;
    extended_chain.push_back(0x00000500u);
    extended_chain.push_back(12u);
    extended_chain.push_back(0x80000000u | (10u << 24u) | 0u);
    for (int i = 0; i < 9; ++i) {
        extended_chain.push_back(0x80000000u);
    }
    expect_error("extended opcode chain exceeds cap", shader_container(extended_chain),
                 dxbc::ErrorCode::ExtendedOpcodeLimit);

    std::vector<std::uint32_t> temp_oob;
    temp_oob.push_back(0x00000500u);
    temp_oob.push_back(0u);
    temp_oob.push_back(dcl_temps(1u));
    temp_oob.push_back(1u);
    temp_oob.push_back(instruction(54u, 4u));
    append_operand(temp_oob, temp_operand(2u));
    append_operand(temp_oob, temp_operand(0u));
    temp_oob[1] = static_cast<std::uint32_t>(temp_oob.size());
    expect_error("temporary register exceeds dcl_temps", shader_container(temp_oob),
                 dxbc::ErrorCode::RegisterOutOfBounds);

    std::vector<std::uint32_t> cb_oob;
    cb_oob.push_back(0x00000500u);
    cb_oob.push_back(0u);
    cb_oob.push_back(dcl_temps(1u));
    cb_oob.push_back(1u);
    cb_oob.push_back(instruction(54u, 5u));
    append_operand(cb_oob, temp_operand(0u));
    append_operand(cb_oob, cb_operand(99u, 0u));
    cb_oob[1] = static_cast<std::uint32_t>(cb_oob.size());
    expect_error("constant-buffer slot exceeds limit", shader_container(cb_oob),
                 dxbc::ErrorCode::ConstantBufferOutOfBounds);

    std::vector<std::uint32_t> relative_oob;
    relative_oob.push_back(0x00000500u);
    relative_oob.push_back(0u);
    relative_oob.push_back(dcl_temps(1u));
    relative_oob.push_back(1u);
    relative_oob.push_back(instruction(54u, 5u));
    append_operand(relative_oob, temp_operand(0u));
    relative_oob.push_back(operand_token(0u, 1u, 2u)); // relative source index
    append_operand(relative_oob, temp_operand(99u));  // relative index suboperand
    relative_oob[1] = static_cast<std::uint32_t>(relative_oob.size());
    expect_error("relative-index suboperand exceeds dcl_temps",
                 shader_container(relative_oob),
                 dxbc::ErrorCode::RegisterOutOfBounds);

    std::vector<std::uint32_t> unclosed;
    unclosed.push_back(0x00000500u);
    unclosed.push_back(0u);
    unclosed.push_back(dcl_temps(1u));
    unclosed.push_back(1u);
    unclosed.push_back(instruction(31u, 2u));
    append_operand(unclosed, temp_operand(0u));
    unclosed.push_back(instruction(48u, 0u));
    unclosed.push_back(instruction(76u, 2u));
    append_operand(unclosed, temp_operand(0u));
    unclosed[1] = static_cast<std::uint32_t>(unclosed.size());
    expect_error("unclosed if/loop/switch", shader_container(unclosed),
                 dxbc::ErrorCode::ControlFlowUnclosed);

    std::vector<std::uint32_t> mismatch;
    mismatch.push_back(0x00000500u);
    mismatch.push_back(0u);
    mismatch.push_back(dcl_temps(1u));
    mismatch.push_back(1u);
    mismatch.push_back(instruction(31u, 2u));
    append_operand(mismatch, temp_operand(0u));
    mismatch.push_back(instruction(22u, 0u));
    mismatch[1] = static_cast<std::uint32_t>(mismatch.size());
    expect_error("endif/endloop mismatch", shader_container(mismatch),
                 dxbc::ErrorCode::ControlFlowMismatch);

    std::vector<std::uint32_t> too_deep;
    too_deep.push_back(0x00000500u);
    too_deep.push_back(0u);
    too_deep.push_back(dcl_temps(1u));
    too_deep.push_back(1u);
    for (int i = 0; i < 65; ++i) {
        too_deep.push_back(instruction(31u, 2u));
        append_operand(too_deep, temp_operand(0u));
    }
    too_deep[1] = static_cast<std::uint32_t>(too_deep.size());
    expect_error("control-flow nesting exceeds 64", shader_container(too_deep),
                 dxbc::ErrorCode::ControlFlowTooDeep);
}

void test_mutation_smoke() {
    const Bytes seed_container = make_valid_container().bytes;
    for (std::size_t i = 0; i < seed_container.size(); ++i) {
        Bytes mutated = seed_container;
        mutated[i] ^= 0xffu;
        (void)dxbc::check(mutated);
    }

    std::uint32_t state = 0x5eed1234u;
    for (std::size_t length = 0; length < 257u; ++length) {
        Bytes random_bytes(length);
        for (std::uint8_t& byte : random_bytes) {
            state ^= state << 13u;
            state ^= state >> 17u;
            state ^= state << 5u;
            byte = static_cast<std::uint8_t>(state);
        }
        (void)dxbc::check(random_bytes);
    }
    ++passes;
}

} // namespace

int main() {
    test_container_and_chunk_tables();
    test_reflection_and_signatures();
    test_shader_decoder();
    test_mutation_smoke();

    std::cout << "acceptance tests: " << passes << " passed, "
              << failures << " failed\n";
    return failures == 0 ? 0 : 1;
}
