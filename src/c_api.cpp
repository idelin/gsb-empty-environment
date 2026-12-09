#include "tdr/tdr_c.h"
#include "tdr/tdr.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

struct tdr_router {
  tdr::Network net;
  std::unique_ptr<tdr::Router> router;
};

namespace {

void copy_json(char *buf, size_t len, const std::string &json) {
  if (buf == nullptr || len == 0) return;
  const size_t n = std::min(len - 1, json.size());
  std::memcpy(buf, json.data(), n);
  buf[n] = '\0';
}

tdr_router *make_handle(tdr::Network net, char *err_buf, size_t err_len) {
  tdr::Error err;
  if (!net.finalize(err)) {
    if (err_buf && err_len) {
      std::string m = tdr::status_name(err.code);
      if (!err.message.empty()) m += ": " + err.message;
      copy_json(err_buf, err_len, m);
    }
    return nullptr;
  }
  auto *h = new tdr_router();
  h->net = std::move(net);
  h->router = std::make_unique<tdr::Router>(h->net);
  h->router->build_landmarks(8);
  return reinterpret_cast<tdr_router *>(h);
}

} // namespace

extern "C" {

TDR_API tdr_router *tdr_router_load(const char *path, char *err_buf,
                                     size_t err_len) {
  if (!path) return nullptr;
  FILE *probe = std::fopen(path, "rb");
  if (!probe) {
    if (err_buf && err_len) {
      std::string m = "cannot open file: ";
      m += path;
      copy_json(err_buf, err_len, m);
    }
    return nullptr;
  }
  char magic[8] = {};
  size_t rd = std::fread(magic, 1, sizeof(magic), probe);
  std::fclose(probe);
  (void)rd;

  tdr::Network net;
  tdr::Error err;
  bool ok = false;
  if (std::memcmp(magic, "TDRBIN1\0", 8) == 0)
    ok = tdr::load_binary_network_file(path, net, err);
  else
    ok = tdr::load_text_network_file(path, net, err);
  if (!ok) {
    if (err_buf && err_len) {
      std::string m = tdr::status_name(err.code);
      if (!err.message.empty()) m += ": " + err.message;
      copy_json(err_buf, err_len, m);
    }
    return nullptr;
  }
  return make_handle(std::move(net), err_buf, err_len);
}

TDR_API tdr_router *tdr_router_load_text(const char *text, size_t len,
                                         char *err_buf, size_t err_len) {
  if (!text) return nullptr;
  tdr::Network net;
  tdr::Error err;
  std::string s(text, len);
  if (!tdr::load_text_network_string(s, net, err)) {
    if (err_buf && err_len) {
      std::string m = tdr::status_name(err.code);
      if (!err.message.empty()) m += ": " + err.message;
      copy_json(err_buf, err_len, m);
    }
    return nullptr;
  }
  return make_handle(std::move(net), err_buf, err_len);
}

TDR_API void tdr_router_destroy(tdr_router *handle) {
  delete reinterpret_cast<tdr_router *>(handle);
}

TDR_API void tdr_router_build_landmarks(tdr_router *handle, int landmark_count) {
  if (!handle) return;
  auto *h = reinterpret_cast<tdr_router *>(handle);
  h->router->build_landmarks(landmark_count);
}

TDR_API int tdr_earliest(tdr_router *handle, uint32_t src, uint32_t dst,
                         double departure, double *out_arrival,
                         double *out_duration, char *json_buf,
                         size_t json_len) {
  if (!handle) return static_cast<int>(tdr::StatusCode::InternalError);
  auto *h = reinterpret_cast<tdr_router *>(handle);
  tdr::QueryRequest q;
  q.src = src;
  q.dst = dst;
  q.type = tdr::QueryType::ExactDeparture;
  q.t0 = departure;
  q.landmark_count = h->router->landmark_count() > 0 ? h->router->landmark_count() : 8;
  tdr::RouteResult r = h->router->answer(q);
  if (json_buf && json_len) copy_json(json_buf, json_len, r.to_json());
  if (r.ok()) {
    if (out_arrival) *out_arrival = r.arrival;
    if (out_duration) *out_duration = r.duration;
  }
  return static_cast<int>(r.status);
}

TDR_API int tdr_optimal(tdr_router *handle, uint32_t src, uint32_t dst,
                        double lo, double hi, double *out_departure,
                        double *out_duration, char *json_buf, size_t json_len) {
  if (!handle) return static_cast<int>(tdr::StatusCode::InternalError);
  auto *h = reinterpret_cast<tdr_router *>(handle);
  tdr::QueryRequest q;
  q.src = src;
  q.dst = dst;
  q.type = tdr::QueryType::OptimalWindow;
  q.t0 = lo;
  q.t1 = hi;
  q.landmark_count = h->router->landmark_count() > 0 ? h->router->landmark_count() : 8;
  tdr::RouteResult r = h->router->answer(q);
  if (json_buf && json_len) copy_json(json_buf, json_len, r.to_json());
  if (r.ok()) {
    if (out_departure) *out_departure = r.departure;
    if (out_duration) *out_duration = r.duration;
  }
  return static_cast<int>(r.status);
}

TDR_API char *tdr_batch_text_alloc(tdr_router *handle, const char *queries,
                                   size_t len) {
  if (!handle || !queries) return nullptr;
  auto *h = reinterpret_cast<tdr_router *>(handle);
  std::vector<tdr::QueryRequest> qs;
  tdr::Error err;
  if (!tdr::load_queries_text(std::string(queries, len), qs, err)) return nullptr;
  std::vector<tdr::RouteResult> rs = h->router->answer_batch(qs);
  std::string out = "[";
  for (std::size_t i = 0; i < rs.size(); ++i) {
    if (i) out.push_back(',');
    out += rs[i].to_json();
  }
  out.push_back(']');
  char *buf = static_cast<char *>(std::malloc(out.size() + 1));
  if (!buf) return nullptr;
  std::memcpy(buf, out.data(), out.size());
  buf[out.size()] = '\0';
  return buf;
}

TDR_API void tdr_free(void *ptr) { std::free(ptr); }

TDR_API const char *tdr_version(void) { return "tdr-1.0.0"; }

} // extern "C"
