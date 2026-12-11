#ifndef WARC_STREAM_DIGEST_HPP
#define WARC_STREAM_DIGEST_HPP

#include "warc/warc.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace warc::detail {

class Sha1 {
 public:
  Sha1();
  void reset();
  void update(const std::uint8_t* data, std::size_t size);
  std::array<std::uint8_t, 20> finalize();

 private:
  void transform(const std::uint8_t* block);

  std::array<std::uint32_t, 5> state_{};
  std::array<std::uint8_t, 64> buffer_{};
  std::size_t buffer_length_ = 0;
  std::uint64_t bit_length_ = 0;
};

class Sha256 {
 public:
  Sha256();
  void reset();
  void update(const std::uint8_t* data, std::size_t size);
  std::array<std::uint8_t, 32> finalize();

 private:
  void transform(const std::uint8_t* block);

  std::array<std::uint32_t, 8> state_{};
  std::array<std::uint8_t, 64> buffer_{};
  std::size_t buffer_length_ = 0;
  std::uint64_t bit_length_ = 0;
};

std::string base32_encode(const std::uint8_t* data, std::size_t size);
std::vector<std::uint8_t> decode_digest_value(std::string_view algorithm,
                                               std::string_view value);

class DigestVerifier {
 public:
  void reset();
  void set_enabled(bool enabled) noexcept { enabled_ = enabled; }
  void add_header(std::string_view name, std::string_view value,
                  std::uint64_t offset);
  void update(ByteSpan payload);
  std::vector<ParseError> verify(std::uint64_t payload_end_offset);

 private:
  struct Spec {
    std::string name;
    std::string algorithm;
    std::string value;
    std::uint64_t offset = 0;
  };

  bool enabled_ = true;
  bool want_sha1_ = false;
  bool want_sha256_ = false;
  Sha1 sha1_;
  Sha256 sha256_;
  std::vector<Spec> specs_;
};

}  // namespace warc::detail

#endif
