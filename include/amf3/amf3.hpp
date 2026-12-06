#pragma once

// amf3_secure: C++17 defensive AMF3 decoder for untrusted network endpoints.
//
// Public entry points:
//   amf3::parse(data, size, options)        -> Value or throws amf3::Amf3Error
//   amf3::parseSafe(...)                    -> ParseOutcome (no exceptions)
//   amf3::Encoder / amf3::ByteWriter        -> test fixtures / round-trip
//   amf3::decodeU29 / amf3::signExtendS29   -> low-level U29 helpers
//
// The default dialect is amf3::Dialect::Streaming, which matches the task
// contract marker range 0x00..0x11 with Dictionary at 0x11 and the three
// independent reference tables (strings, objects, traits).  Use
// Dialect::AdobeClassic for the PyAMF/Flex/Wireshark marker numbering or
// Dialect::Auto for whole-stream fallback.

#include "amf3/dialect.hpp"
#include "amf3/error.hpp"
#include "amf3/markers.hpp"
#include "amf3/options.hpp"
#include "amf3/parser.hpp"
#include "amf3/u29.hpp"
#include "amf3/utf8.hpp"
#include "amf3/value.hpp"
#include "amf3/writer.hpp"
