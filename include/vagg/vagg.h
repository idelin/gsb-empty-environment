#pragma once

/// Umbrella header for the vagg memory-bounded vectorised aggregation library.

#include "vagg/aggregation.h"
#include "vagg/data_chunk.h"
#include "vagg/memory_pool.h"
#include "vagg/spill_store.h"

#define VAGG_VERSION_MAJOR 1
#define VAGG_VERSION_MINOR 0
#define VAGG_VERSION_PATCH 0

namespace vagg {

/// Convenience aliases for embedding code that uses shorter names.
using Column = Vector;
using Chunk = DataChunk;
using HashAggregator = Aggregator;
using GroupByAggregator = Aggregator;
using MemoryArena = MemoryPool;
using AggregatorOptions = AggregationOptions;
using AggregationRow = ResultRow;

}  // namespace vagg
