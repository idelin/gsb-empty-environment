#pragma once

// apkguard: pure C++17 APK signature-block and ZIP structure integrity
// audit library. No external dependencies; SHA-256 and CRC-32 are built in.
// Public-key signature verification is injected through apkguard::SignatureVerifier.

#include "apkguard/audit.hpp"
#include "apkguard/byteio.hpp"
#include "apkguard/crc32.hpp"
#include "apkguard/issue.hpp"
#include "apkguard/merkle.hpp"
#include "apkguard/sha256.hpp"
#include "apkguard/signing.hpp"
#include "apkguard/zip.hpp"
