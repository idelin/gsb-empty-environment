#pragma once

// spdmv -- embeddable, dependency-free C++17 verification library for the
// DMTF SPDM v1.2 (DSP0274) handshake: wire parsing, capability/algorithm
// policy, cross-message transcript hashes (VCA / M1 / M2 / L1 / L2 / TH1 /
// TH2) and strict phase-machine / replay enforcement.

#include "spdmv/algorithms.hpp"
#include "spdmv/capabilities.hpp"
#include "spdmv/constants.hpp"
#include "spdmv/endian.hpp"
#include "spdmv/error.hpp"
#include "spdmv/hash.hpp"
#include "spdmv/messages.hpp"
#include "spdmv/sha2.hpp"
#include "spdmv/transcript.hpp"
#include "spdmv/verifier.hpp"
