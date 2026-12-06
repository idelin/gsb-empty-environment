#ifndef B6700_ARBITER_UMBRELLA_HPP
#define B6700_ARBITER_UMBRELLA_HPP

// Burroughs B6700/B7700 tag-word isolation arbitration engine.
// Pure C++17 standard library, header-only, embeddable in a simulator kernel.
//
//   #include <b6700.hpp>
//   using namespace b6700;
//   TagArbiter arbiter;
//
// The memory-execution subsystem routes tag writes / descriptor accesses /
// IRW-SIRW resolution through TagArbiter; the procedure-call subsystem routes
// PCW entry and frame return through it. See README.md for the security model.

#include "b6700/arbiter.hpp"

#endif
