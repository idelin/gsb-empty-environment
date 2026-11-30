#pragma once

#include <cstddef>
#include <map>
#include <string>

namespace mountguard {

namespace path_util {

std::string lexical_normalize(const std::string& path,
                              const std::string& base = "/");
bool is_absolute(const std::string& path) noexcept;
bool is_prefix(const std::string& prefix, const std::string& path) noexcept;
std::string join(const std::string& base, const std::string& relative);
std::string parent(const std::string& path);
std::string relative_to(const std::string& ancestor,
                        const std::string& path);
std::size_t depth(const std::string& path) noexcept;

}  // namespace path_util

struct PathNormalizerOptions {
  std::string cwd{"/"};
  std::map<std::string, std::string> symlinks;
  std::size_t max_symlink_hops{40};
};

struct PathNormalization {
  bool ok{false};
  bool input_was_relative{false};
  bool changed{false};
  bool resolved_symlink{false};
  std::string value;
  std::string error;
};

class PathNormalizer {
 public:
  explicit PathNormalizer(PathNormalizerOptions options = {});

  PathNormalization normalize(const std::string& path) const;

  const std::string& cwd() const noexcept { return cwd_; }

 private:
  std::string cwd_;
  std::map<std::string, std::string> symlinks_;
  std::size_t max_symlink_hops_{40};
};

}  // namespace mountguard
