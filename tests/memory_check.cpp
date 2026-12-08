#include "gsb/sexpr.hpp"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::atomic<long> g_live_allocations{0};

void* trackedAllocate(std::size_t size) {
  void* pointer = std::malloc(size == 0 ? 1 : size);
  if (pointer == nullptr) {
    throw std::bad_alloc();
  }
  g_live_allocations.fetch_add(1, std::memory_order_relaxed);
  return pointer;
}

void trackedDeallocate(void* pointer) noexcept {
  if (pointer != nullptr) {
    std::free(pointer);
    g_live_allocations.fetch_sub(1, std::memory_order_relaxed);
  }
}

[[noreturn]] void fail(const char* message) {
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
}

void runWhole(std::string_view input) {
  gsb::sexpr::EventCollector sink;
  gsb::sexpr::IncrementalParser parser;
  gsb::sexpr::ParseError error = parser.feed(input, sink);
  if (!error) {
    error = parser.finish(sink);
  }
  if (error) {
    fail("whole parse returned an error");
  }
}

void runBytewise(const std::string& input) {
  gsb::sexpr::EventCollector sink;
  gsb::sexpr::IncrementalParser parser;
  gsb::sexpr::ParseError error{};
  for (std::size_t index = 0; index < input.size(); ++index) {
    std::string_view chunk(input.data() + index, 1);
    error = parser.feed(chunk, sink);
    if (error) {
      break;
    }
  }
  if (!error) {
    error = parser.finish(sink);
  }
  if (error) {
    fail("bytewise parse returned an error");
  }
}

void runAtCut(const std::string& input, std::size_t cut) {
  if (cut >= input.size()) {
    cut = input.size() / 2;
  }
  gsb::sexpr::EventCollector sink;
  gsb::sexpr::IncrementalParser parser;
  gsb::sexpr::ParseError error = parser.feed(
      std::string_view(input.data(), cut), sink);
  if (!error) {
    error = parser.feed(std::string_view(input.data() + cut,
                                        input.size() - cut),
                        sink);
  }
  if (!error) {
    error = parser.finish(sink);
  }
  if (error) {
    fail("split parse returned an error");
  }
}

}  // namespace

void* operator new(std::size_t size) {
  return trackedAllocate(size);
}

void* operator new[](std::size_t size) {
  return trackedAllocate(size);
}

void operator delete(void* pointer) noexcept {
  trackedDeallocate(pointer);
}

void operator delete[](void* pointer) noexcept {
  trackedDeallocate(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
  trackedDeallocate(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
  trackedDeallocate(pointer);
}

int main() {
  static_assert(sizeof(gsb::sexpr::IncrementalParser) <= 64U * 1024U);
  std::printf("IncrementalParser fixed state: %zu bytes (limit 65536)\n",
              sizeof(gsb::sexpr::IncrementalParser));

  std::vector<std::string> samples = {
      "(define (move agent target) (pair (agent . target) (when (clear? target))))",
      R"("A\n\x41\x42\u0042\U00000043\"utf8-\xC3\xA9\xE4\xB8\xAD")",
      "; line comment\n"
      "#| outer #| nested |# ignored ( ) \" ; |#\n"
      "(pair . \"café-中-€\")",
  };

  std::string deep_lists(gsb::sexpr::kMaxNestingDepth, '(');
  deep_lists.append(gsb::sexpr::kMaxNestingDepth, ')');
  samples.push_back(std::move(deep_lists));

  std::string long_atom(12000, 'x');
  samples.push_back(std::move(long_atom));

  std::string long_string = "\"";
  long_string.append(20000, 'y');
  long_string += R"(\x41\u4e2d)";
  long_string.push_back('"');
  samples.push_back(std::move(long_string));

  const long baseline = g_live_allocations.load(std::memory_order_relaxed);

  for (int round = 0; round < 12; ++round) {
    for (const std::string& sample : samples) {
      const long before = g_live_allocations.load(std::memory_order_relaxed);
      runWhole(sample);
      if (g_live_allocations.load(std::memory_order_relaxed) != before) {
        fail("whole parse retained allocations");
      }

      runBytewise(sample);
      if (g_live_allocations.load(std::memory_order_relaxed) != before) {
        fail("bytewise parse retained allocations");
      }

      runAtCut(sample, sample.size() / 2);
      if (g_live_allocations.load(std::memory_order_relaxed) != before) {
        fail("split parse retained allocations");
      }
    }
  }

  const long final_live = g_live_allocations.load(std::memory_order_relaxed);
  if (final_live != baseline) {
    std::fprintf(stderr, "unexpected live allocations: baseline=%ld final=%ld\n",
                 baseline, final_live);
    return 1;
  }

  std::printf("memory allocation balance check passed\n");
  return 0;
}
