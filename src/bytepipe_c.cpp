#include "bytepipe/bytepipe_c.h"

#include "bytepipe/bytepipe.hpp"

#include <cstdint>
#include <new>

struct bp_processor {
  bytepipe::ByteStreamPreprocessor* proc;
};

extern "C" bp_options bp_default_options(void) {
  bp_options o;
  o.delimiter = static_cast<uint8_t>(bytepipe::Options{}.delimiter);
  o.strip_crlf = 1;
  o.unescape_backslash = 1;
  o.sanitize_utf8 = 1;
  o.emit_final_empty = 1;
  return o;
}

extern "C" bp_processor* bp_create(const bp_options* options) {
  bytepipe::Options opt;
  if (options != nullptr) {
    opt.delimiter = options->delimiter;
    opt.strip_crlf = options->strip_crlf != 0;
    opt.unescape_backslash = options->unescape_backslash != 0;
    opt.sanitize_utf8 = options->sanitize_utf8 != 0;
    opt.emit_final_empty = options->emit_final_empty != 0;
  }
  bp_processor* p = new (std::nothrow) bp_processor{};
  if (p == nullptr) return nullptr;
  p->proc = new (std::nothrow) bytepipe::ByteStreamPreprocessor(opt);
  if (p->proc == nullptr) {
    delete p;
    return nullptr;
  }
  return p;
}

extern "C" void bp_destroy(bp_processor* p) {
  if (p == nullptr) return;
  delete p->proc;
  delete p;
}

extern "C" void bp_reset(bp_processor* p) {
  if (p != nullptr && p->proc != nullptr) p->proc->reset();
}

namespace {
struct CCallbackBridge {
  bp_record_callback fn;
  void* user;

  void operator()(bytepipe::ByteSpan record) const {
    fn(user, record.data, record.size);
  }
};
} // namespace

extern "C" int bp_feed(bp_processor* p, const void* data, size_t len,
                       bp_record_callback cb, void* user) {
  if (p == nullptr || p->proc == nullptr || cb == nullptr ||
      (data == nullptr && len != 0)) {
    return -1;
  }
  CCallbackBridge bridge{cb, user};
  p->proc->feed(data, len, bridge);
  return 0;
}

extern "C" int bp_finish(bp_processor* p, bp_record_callback cb, void* user) {
  if (p == nullptr || p->proc == nullptr || cb == nullptr) return -1;
  CCallbackBridge bridge{cb, user};
  p->proc->finish(bridge);
  return 0;
}

extern "C" size_t bp_output_capacity(const bp_processor* p) {
  if (p == nullptr || p->proc == nullptr) return 0;
  return p->proc->output_capacity();
}
