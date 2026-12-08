#include <cstdio>
#include <string>

import gsb.sexpr;

int main() {
  gsb::sexpr::EventCollector sink;
  gsb::sexpr::IncrementalParser parser;

  gsb::sexpr::ParseError error = parser.feed("(module \"ok\\n\\x41\")", sink);
  if (error) {
    std::fprintf(stderr, "feed failed: %s\n", error.message.c_str());
    return 1;
  }
  error = parser.finish(sink);
  if (error) {
    std::fprintf(stderr, "finish failed: %s\n", error.message.c_str());
    return 2;
  }
  if (sink.events.size() != 4) {
    std::fprintf(stderr, "expected 4 events, got %zu\n", sink.events.size());
    return 3;
  }
  if (sink.events[2].value != std::string("ok\nA")) {
    std::fprintf(stderr, "unexpected string value\n");
    return 4;
  }
  std::printf("module smoke passed\n");
  return 0;
}
