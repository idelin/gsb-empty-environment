#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "evtx/evtx.h"
#include "evtx_byte_reader.h"

namespace evtx {

struct BinXmlContext {
    const std::uint8_t* chunkBase;
    std::size_t chunkSize;
    unsigned maxDepth;
    unsigned elementDepth = 0;
    unsigned templateDepth = 0;
    std::vector<std::uint32_t> activeTemplateOffsets;
};

EvtxError parseBinXmlPayload(const std::uint8_t* payload, std::size_t payloadSize,
                             const std::uint8_t* chunkBase, std::size_t chunkSize,
                             const EvtxParseOptions& options) noexcept;

EvtxError parseBinXmlStream(ByteReader& reader, BinXmlContext& context,
                            bool requireEndOfStream) noexcept;

}  // namespace evtx
