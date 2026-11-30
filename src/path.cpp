#include "mountguard/path.hpp"

#include <algorithm>
#include <deque>
#include <utility>
#include <vector>

namespace mountguard {
namespace {

std::deque<std::string> split_components(const std::string& path) {
  std::deque<std::string> components;
  std::size_t begin = 0;
  while (begin <= path.size()) {
    const std::size_t end = path.find('/', begin);
    const std::size_t stop =
        end == std::string::npos ? path.size() : end;
    if (stop > begin) {
      components.push_back(path.substr(begin, stop - begin));
    }
    if (end == std::string::npos) {
      break;
    }
    begin = end + 1U;
  }
  return components;
}

std::string make_path(const std::vector<std::string>& components) {
  if (components.empty()) {
    return "/";
  }
  std::string result;
  for (const std::string& component : components) {
    result.push_back('/');
    result.append(component);
  }
  return result;
}

std::string join_components(const std::vector<std::string>& components,
                            const std::string& component) {
  std::string result = make_path(components);
  if (result == "/") {
    result.append(component);
  } else {
    result.push_back('/');
    result.append(component);
  }
  return result;
}

}  // namespace

namespace path_util {

std::string lexical_normalize(const std::string& path,
                              const std::string& base) {
  std::string combined;
  if (is_absolute(path)) {
    combined = path;
  } else {
    const std::string effective_base = base.empty() ? "/" : base;
    if (path.empty()) {
      combined = effective_base;
    } else if (effective_base == "/") {
      combined = "/" + path;
    } else {
      combined = effective_base + "/" + path;
    }
  }

  std::vector<std::string> resolved;
  for (const std::string& component : split_components(combined)) {
    if (component == ".") {
      continue;
    }
    if (component == "..") {
      if (!resolved.empty()) {
        resolved.pop_back();
      }
      continue;
    }
    resolved.push_back(component);
  }
  return make_path(resolved);
}

bool is_absolute(const std::string& path) noexcept {
  return !path.empty() && path.front() == '/';
}

bool is_prefix(const std::string& prefix, const std::string& path) noexcept {
  if (prefix.empty() || !is_absolute(path)) {
    return false;
  }
  if (prefix == "/") {
    return true;
  }
  if (path == prefix) {
    return true;
  }
  return path.size() > prefix.size() &&
         path.compare(0U, prefix.size(), prefix) == 0 &&
         path[prefix.size()] == '/';
}

std::string join(const std::string& base, const std::string& relative) {
  const std::string effective_base = base.empty() ? "/" : base;
  std::size_t begin = 0;
  while (begin < relative.size() && relative[begin] == '/') {
    ++begin;
  }
  if (begin == relative.size()) {
    return lexical_normalize(effective_base);
  }
  if (effective_base == "/") {
    return lexical_normalize("/" + relative.substr(begin));
  }
  return lexical_normalize(effective_base + "/" + relative.substr(begin));
}

std::string parent(const std::string& path) {
  const std::string normalized = lexical_normalize(path);
  if (normalized == "/") {
    return "/";
  }
  const std::size_t separator = normalized.rfind('/');
  if (separator == 0U || separator == std::string::npos) {
    return "/";
  }
  return normalized.substr(0U, separator);
}

std::string relative_to(const std::string& ancestor,
                        const std::string& path) {
  if (ancestor == path) {
    return "/";
  }
  if (!is_prefix(ancestor, path)) {
    return {};
  }
  if (ancestor == "/") {
    return path;
  }
  return path.substr(ancestor.size());
}

std::size_t depth(const std::string& path) noexcept {
  if (!is_absolute(path) || path == "/") {
    return 0U;
  }
  std::size_t count = 0U;
  bool in_component = false;
  for (const char character : path) {
    if (character == '/') {
      in_component = false;
    } else if (!in_component) {
      ++count;
      in_component = true;
    }
  }
  return count;
}

}  // namespace path_util

PathNormalizer::PathNormalizer(PathNormalizerOptions options)
    : cwd_(path_util::lexical_normalize(options.cwd, "/")),
      max_symlink_hops_(options.max_symlink_hops) {
  for (const auto& entry : options.symlinks) {
    const std::string key =
        path_util::lexical_normalize(entry.first, cwd_);
    symlinks_.insert_or_assign(key, entry.second);
  }
}

PathNormalization PathNormalizer::normalize(const std::string& path) const {
  PathNormalization result;
  if (path.empty()) {
    result.error = "path is empty";
    return result;
  }
  if (path.find('\0') != std::string::npos) {
    result.error = "path contains a NUL byte";
    return result;
  }

  result.input_was_relative = !path_util::is_absolute(path);
  const std::string original =
      result.input_was_relative ? cwd_ + "/" + path : path;

  std::deque<std::string> pending = split_components(original);
  std::vector<std::string> resolved;
  std::size_t hops = 0U;

  while (!pending.empty()) {
    const std::string component = pending.front();
    pending.pop_front();

    if (component.empty() || component == ".") {
      continue;
    }
    if (component == "..") {
      if (!resolved.empty()) {
        resolved.pop_back();
      }
      continue;
    }

    const std::string candidate = join_components(resolved, component);
    const auto link = symlinks_.find(candidate);
    if (link == symlinks_.end()) {
      resolved.push_back(component);
      continue;
    }

    if (hops >= max_symlink_hops_) {
      result.error = "symlink resolution limit exceeded at " + candidate;
      return result;
    }
    ++hops;
    result.resolved_symlink = true;

    if (link->second.empty()) {
      result.error = "symlink has an empty target at " + candidate;
      return result;
    }

    if (path_util::is_absolute(link->second)) {
      resolved.clear();
    }
    std::deque<std::string> target = split_components(link->second);
    while (!target.empty()) {
      pending.push_front(target.back());
      target.pop_back();
    }
  }

  result.value = make_path(resolved);
  result.changed = result.value != original;
  result.ok = true;
  return result;
}

}  // namespace mountguard
