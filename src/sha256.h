#ifndef APKGUARD_SHA256_H_
#define APKGUARD_SHA256_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace apkguard {
namespace detail {

class Sha256 {
 public:
  Sha256();

  void Update(const std::uint8_t* data, std::size_t size);
  std::array<std::uint8_t, 32> Finish();

 private:
  void Transform(const std::uint8_t block[64]);

  std::array<std::uint32_t, 8> state_;
  std::array<std::uint8_t, 64> buffer_;
  std::size_t buffer_size_;
  std::uint64_t total_size_;
  bool finished_;
};

std::array<std::uint8_t, 32> Sha256Digest(const std::uint8_t* data,
                                          std::size_t size);

}  // namespace detail
}  // namespace apkguard

#endif  // APKGUARD_SHA256_H_
