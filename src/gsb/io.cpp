#include "gsb/io.hpp"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace gsb {

bool parse_i64(const char*& cursor, i64& value) {
  const char* p = cursor;
  bool negative = false;
  if (*p == '+' || *p == '-') {
    negative = (*p == '-');
    ++p;
  }
  if (*p < '0' || *p > '9') return false;

  const uint64_t limit =
      negative ? static_cast<uint64_t>(INT64_MAX) + 1u
               : static_cast<uint64_t>(INT64_MAX);
  uint64_t magnitude = 0;
  while (*p >= '0' && *p <= '9') {
    const unsigned digit = static_cast<unsigned>(*p - '0');
    if (magnitude > (limit - digit) / 10u) return false;  // overflow
    magnitude = magnitude * 10u + digit;
    ++p;
  }
  if (negative) {
    value = magnitude == static_cast<uint64_t>(INT64_MAX) + 1u
                ? INT64_MIN
                : -static_cast<i64>(magnitude);
  } else {
    value = static_cast<i64>(magnitude);
  }
  cursor = p;
  return true;
}

namespace {

// Buffered token scanner for the canonical line/token graph format.
class Scanner {
 public:
  explicit Scanner(FILE* input) : input_(input) {}

  bool bad() const { return bad_; }

  bool next_i64(i64& out) {
    int c = skip_ignored();
    if (c == EOF) return false;
    bool negative = false;
    if (c == '+' || c == '-') {
      negative = (c == '-');
      c = read_char();
    }
    if (c < '0' || c > '9') return false;
    const uint64_t limit =
        negative ? static_cast<uint64_t>(INT64_MAX) + 1u
                 : static_cast<uint64_t>(INT64_MAX);
    uint64_t magnitude = 0;
    bool any = false;
    while (c >= '0' && c <= '9') {
      any = true;
      const unsigned digit = static_cast<unsigned>(c - '0');
      if (magnitude > (limit - digit) / 10u) {
        bad_ = true;
        return false;  // integer overflow
      }
      magnitude = magnitude * 10u + digit;
      c = read_char();
    }
    if (!any) return false;
    unget(c);  // push back the delimiter/EOF
    if (negative) {
      out = magnitude == static_cast<uint64_t>(INT64_MAX) + 1u
                ? INT64_MIN
                : -static_cast<i64>(magnitude);
    } else {
      out = static_cast<i64>(magnitude);
    }
    return true;
  }

  bool next_nonnegative_int(int& out) {
    i64 value = 0;
    if (!next_i64(value)) return false;
    if (value < 0 || value > static_cast<i64>(INT_MAX)) {
      bad_ = true;
      return false;
    }
    out = static_cast<int>(value);
    return true;
  }

 private:
  int read_char() {
    if (pos_ == len_) {
      len_ = static_cast<size_t>(fread(buffer_, 1, kBufferSize, input_));
      pos_ = 0;
      if (len_ == 0) return EOF;
    }
    return buffer_[pos_++];
  }

  void unget(int c) {
    if (c == EOF) return;
    if (pos_ > 0) {
      buffer_[--pos_] = static_cast<char>(c);
    } else {
      // Buffer exhausted exactly after the last digit; grow a one-char
      // pushback by shifting is unnecessary because callers only need the
      // delimiter to be re-read by skip_ignored(); but pos_==0 means the
      // previous read refilled.  Handle via a tiny pushback slot.
      pushback_ = c;
      has_pushback_ = true;
    }
  }

  int skip_ignored() {
    for (;;) {
      int c = has_pushback_ ? (has_pushback_ = false, pushback_)
                            : read_char();
      if (c == EOF) return EOF;
      if (c == '#') {
        while (c != '\n' && c != EOF) c = read_char();
        continue;
      }
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
          c == '\f')
        continue;
      return c;
    }
  }

  static constexpr size_t kBufferSize = 1 << 20;
  FILE* input_;
  char buffer_[kBufferSize];
  size_t len_ = 0;
  size_t pos_ = 0;
  int pushback_ = 0;
  bool has_pushback_ = false;
  bool bad_ = false;
};

FILE* open_path(const std::string& path) {
  if (path.empty() || path == "-") return stdin;
  return std::fopen(path.c_str(), "rb");
}

}  // namespace

LoadedGraph load_graph_text(const std::string& path) {
  LoadedGraph result;
  FILE* file = open_path(path);
  if (file == nullptr) {
    result.error = "cannot open graph file: " + path + ": " +
                   std::strerror(errno);
    return result;
  }
  if (file == stdin) {
    result = load_graph_file(stdin);
  } else {
    result = load_graph_file(file);
    std::fclose(file);
  }
  return result;
}

LoadedGraph load_graph_file(FILE* input) {
  LoadedGraph result;
  Scanner scanner(input);
  int n = 0, m = 0;
  if (!scanner.next_nonnegative_int(n) ||
      !scanner.next_nonnegative_int(m)) {
    result.error = "expected first line 'n m' with non-negative integers";
    return result;
  }
  std::vector<Edge> edges;
  edges.reserve(static_cast<size_t>(m));
  for (int i = 0; i < m; ++i) {
    int u = 0, v = 0;
    i64 w = 0;
    if (!scanner.next_nonnegative_int(u) ||
        !scanner.next_nonnegative_int(v) || !scanner.next_i64(w)) {
      result.error = "malformed edge at index " + std::to_string(i) +
                     " (expected 'u v weight')";
      return result;
    }
    edges.push_back(Edge{u, v, w});
  }
  if (!Graph::Create(n, std::move(edges), result.graph, &result.error)) {
    result.ok = false;
    return result;
  }
  result.ok = true;
  return result;
}

bool load_int_list(const std::string& path, std::vector<int>& values,
                   std::string& error) {
  FILE* file = open_path(path);
  if (file == nullptr) {
    error = "cannot open list file: " + path + ": " + std::strerror(errno);
    return false;
  }
  bool ok;
  if (file == stdin) {
    ok = load_int_list_file(stdin, values, error);
  } else {
    ok = load_int_list_file(file, values, error);
    std::fclose(file);
  }
  return ok;
}

bool load_int_list_file(FILE* input, std::vector<int>& values,
                        std::string& error) {
  Scanner scanner(input);
  values.clear();
  int value = 0;
  while (scanner.next_nonnegative_int(value)) values.push_back(value);
  if (scanner.bad()) {
    error = "integer list contains an out-of-range or malformed integer";
    return false;
  }
  if (values.empty()) {
    error = "integer list is empty";
    return false;
  }
  return true;
}

bool write_graph_text(const Graph& graph, const std::string& path,
                      std::string* error) {
  FILE* file = path.empty() || path == "-" ? stdout
                                            : std::fopen(path.c_str(), "wb");
  if (file == nullptr) {
    if (error) *error = "cannot open output file: " + path;
    return false;
  }
  std::fprintf(file, "# gsb-graph-v1\n%d %d\n", graph.n(), graph.m());
  for (int eid = 0; eid < graph.m(); ++eid) {
    const Edge& e = graph.edge(eid);
    std::fprintf(file, "%d %d %lld\n", e.from, e.to,
                  static_cast<long long>(e.weight));
  }
  if (file != stdout) std::fclose(file);
  return true;
}

}  // namespace gsb
