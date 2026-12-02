#pragma once

// S3BootScriptGuard - C++17 verification and sandbox replay library for
// ACPI S3 resume boot-script opcode streams.
//
// Typical host flow:
//   1. Receive the protected S3BootScript table buffer (size/capacity known).
//   2. Build a Policy describing protected memory, PCI blacklist, dispatch
//      whitelist, poll limits and optionally the boot-locked SHA-256.
//   3. VerificationReport report = VerifyTable(table, policy);
//   4. If report.valid, ReplayTable(report, policy, bus) against a sandbox
//      or a guarded firmware bus; otherwise abort S3 resume and log issues.

#include "s3boot_guard/Model.hpp"
#include "s3boot_guard/Policy.hpp"
#include "s3boot_guard/Replay.hpp"
#include "s3boot_guard/ScriptBuilder.hpp"
#include "s3boot_guard/Sha256.hpp"
#include "s3boot_guard/Verifier.hpp"
#include "s3boot_guard/WireFormat.hpp"
