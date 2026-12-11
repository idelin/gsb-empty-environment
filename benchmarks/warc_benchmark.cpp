#include "warc/warc.hpp"

#include "digest.hpp"

#include <chrono>
#include <algorithm>
#include <cstdint>
#include <cctype>
#include <iomanip>
#include <iostream>
#include <utility>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/resource.h>
#endif

namespace {

std::uint64_t parse_size(const std::string& text, std::uint64_t fallback) {
  try {
    std::size_t used = 0;
    std::uint64_t value = std::stoull(text, &used);
    if (used < text.size()) {
      const char suffix = static_cast<char>(
          std::toupper(static_cast<unsigned char>(text[used])));
      if (suffix == 'K') value *= 1024ULL;
      if (suffix == 'M') value *= 1024ULL * 1024ULL;
      if (suffix == 'G') value *= 1024ULL * 1024ULL * 1024ULL;
    }
    return value;
  } catch (...) {
    return fallback;
  }
}

double max_rss_mib() {
#if defined(_WIN32)
  return 0.0;
#else
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) != 0) return 0.0;
#if defined(__APPLE__)
  return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
  return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
#endif
}

}  // namespace

int main(int argc, char** argv) {
  std::uint64_t payload_bytes = 512ULL * 1024ULL * 1024ULL;
  std::size_t chunk_size = 64U * 1024U;
  bool verify_digest = false;

  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--help" || argument == "-h") {
      std::cout << "Usage: warc-benchmark [--bytes N] [--chunk N] "
                   "[--digest]\n";
      return 0;
    } else if (argument == "--digest") {
      verify_digest = true;
    } else if (argument.rfind("--bytes=", 0) == 0) {
      payload_bytes = parse_size(argument.substr(8), payload_bytes);
    } else if (argument == "--bytes" && i + 1 < argc) {
      payload_bytes = parse_size(argv[++i], payload_bytes);
    } else if (argument.rfind("--chunk=", 0) == 0) {
      chunk_size = static_cast<std::size_t>(
          parse_size(argument.substr(8), chunk_size));
    } else if (argument == "--chunk" && i + 1 < argc) {
      chunk_size = static_cast<std::size_t>(
          parse_size(argv[++i], chunk_size));
    }
  }

  if (chunk_size == 0) chunk_size = 64U * 1024U;

  std::vector<std::uint8_t> chunk(chunk_size);
  for (std::size_t i = 0; i < chunk.size(); ++i) {
    chunk[i] = static_cast<std::uint8_t>((i * 131U + 17U) & 0xffU);
  }

  std::string digest_header;
  if (verify_digest) {
    warc::detail::Sha1 hasher;
    std::uint64_t remaining = payload_bytes;
    while (remaining > 0) {
      const std::size_t take = static_cast<std::size_t>(
          std::min<std::uint64_t>(remaining, chunk.size()));
      hasher.update(chunk.data(), take);
      remaining -= take;
    }
    const auto digest = hasher.finalize();
    digest_header = "WARC-Payload-Digest: sha1:" +
                    warc::detail::base32_encode(digest.data(), digest.size()) +
                    "\r\n";
  }

  std::string header =
      "WARC/1.1\r\n"
      "WARC-Type: response\r\n"
      "WARC-Record-ID: <urn:uuid:throughput-benchmark>\r\n"
      "WARC-Date: 2026-12-12T00:00:00Z\r\n" +
      digest_header +
      "Content-Length: " + std::to_string(payload_bytes) + "\r\n" +
      "\r\n";
  static constexpr std::string_view kTail = "\r\n\r\n";

  std::uint64_t forwarded_bytes = 0;
  std::uint64_t byte_checksum = 0;
  warc::Events events;
  events.payload = [&](std::uint64_t, warc::ByteSpan data) {
    forwarded_bytes += data.size();
    for (std::size_t i = 0; i < data.size(); ++i) {
      byte_checksum += static_cast<std::uint64_t>(data[i]) + 0x9e3779b97f4a7c15ULL;
    }
  };
  events.error = [](const warc::ParseError& error) {
    std::cerr << "unexpected parser error at " << error.offset << ": "
              << warc::error_code_name(error.code) << ' ' << error.message
              << '\n';
  };

  warc::Options options;
  options.verify_digests = verify_digest;
  warc::Parser parser(std::move(events), options);

  const auto start = std::chrono::steady_clock::now();
  parser.feed(warc::ByteSpan(
      reinterpret_cast<const std::uint8_t*>(header.data()), header.size()));

  std::uint64_t remaining = payload_bytes;
  while (remaining > 0) {
    const std::size_t take = static_cast<std::size_t>(
        std::min<std::uint64_t>(remaining, chunk.size()));
    parser.feed(warc::ByteSpan(chunk.data(), take));
    remaining -= take;
  }
  parser.feed(warc::ByteSpan(
      reinterpret_cast<const std::uint8_t*>(kTail.data()), kTail.size()));
  const warc::FinishResult result = parser.finish();
  const auto end = std::chrono::steady_clock::now();

  const double seconds =
      std::chrono::duration<double, std::milli>(end - start).count() / 1000.0;
  const std::uint64_t wire_bytes =
      header.size() + payload_bytes + kTail.size();
  const double mebibytes = static_cast<double>(wire_bytes) /
                           (1024.0 * 1024.0);
  const double throughput_mib_s = mebibytes / seconds;

  std::cout << std::fixed << std::setprecision(6);
  std::cout << "payload_bytes=" << payload_bytes << '\n'
            << "chunk_bytes=" << chunk_size << '\n'
            << "digest_verification=" << (verify_digest ? "on" : "off")
            << '\n'
            << "status=" << warc::finish_status_name(result.status) << '\n'
            << "records=" << result.records_completed << '\n'
            << "errors=" << result.error_count << '\n'
            << "forwarded_payload_bytes=" << forwarded_bytes << '\n'
            << "payload_checksum=" << byte_checksum << '\n'
            << "elapsed_seconds=" << seconds << '\n'
            << "throughput_mib_s=" << throughput_mib_s << '\n'
            << "max_rss_mib=" << max_rss_mib() << '\n';

  return (result.status == warc::FinishStatus::Clean &&
          result.error_count == 0 && forwarded_bytes == payload_bytes)
             ? 0
             : 1;
}
