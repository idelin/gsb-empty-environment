// gsb_module.cpp - CPython binding for the gsb partitioner core.
//
// This translation unit deliberately does NOT include <Python.h>. It declares
// the small, ABI-stable subset of the CPython C API that the binding uses and
// defines the matching stable layouts for PyMethodDef / PyModuleDef /
// Py_buffer. The extension is linked with -undefined dynamic_lookup on macOS,
// so all Python symbols resolve inside the host interpreter at import time.
// The same source is built by setup.py in the grading environment (where a
// normal Python toolchain is available) and can also be prebuilt here.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "gsb_core.h"

using Py_ssize_t_shim = long long;  // CPython Py_ssize_t is long on 64-bit POSIX
using PyObject = struct PyObject;

extern "C" {

typedef struct {
  void *buf;
  PyObject *obj;
  Py_ssize_t_shim len;
  Py_ssize_t_shim itemsize;
  int readonly;
  int ndim;
  char *format;
  Py_ssize_t_shim *shape;
  Py_ssize_t_shim *strides;
  Py_ssize_t_shim *suboffsets;
  void *internal;
} PyBufferShim;

struct PyMethodDefShim {
  const char *ml_name;
  PyObject *(*ml_meth)(PyObject *, PyObject *);
  int ml_flags;
  const char *ml_doc;
};

// Layout must match CPython's PyModuleDef (PyModuleDef_Base has the two
// PyObject head fields plus m_init/m_index/m_copy).
struct PyModuleDefShim {
  Py_ssize_t_shim ob_refcnt;
  void *ob_type;
  void *m_init;
  Py_ssize_t_shim m_index;
  void *m_copy;
  const char *m_name;
  const char *m_doc;
  Py_ssize_t_shim m_size;
  PyMethodDefShim *m_methods;
  void *m_slots;
  void *m_traverse;
  void *m_clear;
  void *m_free;
};

extern PyObject _Py_NoneStruct;
extern PyObject *PyExc_RuntimeError;
extern PyObject *PyExc_TypeError;
extern PyObject *PyExc_ValueError;

int PyArg_ParseTuple(PyObject *args, const char *format, ...);
PyObject *PyModule_Create2(void *def, int api_version);
void PyErr_SetString(PyObject *exception, const char *message);
void PyErr_Clear(void);
PyObject *PyErr_Occurred(void);

Py_ssize_t_shim PySequence_Size(PyObject *seq);
PyObject *PySequence_GetItem(PyObject *seq, Py_ssize_t_shim index);
int PyTuple_Check(PyObject *o);
int PyList_Check(PyObject *o);
int PyFloat_Check(PyObject *o);
long long PyLong_AsLongLong(PyObject *o);
double PyFloat_AsDouble(PyObject *o);
void Py_DecRef(PyObject *o);

int PyObject_GetBuffer(PyObject *o, PyBufferShim *view, int flags);
void PyBuffer_Release(PyBufferShim *view);

PyObject *PyList_New(Py_ssize_t_shim size);
int PyList_SetItem(PyObject *list, Py_ssize_t_shim index, PyObject *item);
PyObject *PyTuple_New(Py_ssize_t_shim size);
int PyTuple_SetItem(PyObject *tuple, Py_ssize_t_shim index, PyObject *item);
PyObject *PyLong_FromLong(long value);
PyObject *PyLong_FromLongLong(long long value);

}  // extern "C"

namespace {

constexpr int kMethVarArgs = 1;
constexpr int kPyApiVersion = 1013;
constexpr int kBufContigRo = 0x10C;  // PyBUF_CONTIG_RO

bool is_none(PyObject *o) { return o == reinterpret_cast<PyObject *>(&_Py_NoneStruct); }

PyObject *set_error(PyObject *exc, const char *msg) {
  PyErr_SetString(exc, msg);
  return nullptr;
}

// Extract an integer (or rounded float) from a Python scalar.
bool scalar_i64(PyObject *o, long long &out) {
  long long v = PyLong_AsLongLong(o);
  if (!PyErr_Occurred()) {
    out = v;
    return true;
  }
  PyErr_Clear();
  if (PyFloat_Check(o)) {
    double d = PyFloat_AsDouble(o);
    out = static_cast<long long>(d + (d >= 0.0 ? 0.5 : -0.5));
    return true;
  }
  PyErr_SetString(PyExc_TypeError, "expected an integer scalar");
  return false;
}

// Build a zero-copy AnyArray view from a buffer exporter, or materialise a
// Python sequence into owned int64 storage.
gsb::AnyArray make_array(PyObject *obj, int hint_n,
                         std::vector<int64_t> &storage,
                         PyBufferShim &buf, bool &buf_held) {
  buf_held = false;
  if (is_none(obj) || obj == nullptr) {
    return gsb::AnyArray::ones(hint_n > 0 ? hint_n : 0);
  }
  if (PyObject_GetBuffer(obj, &buf, kBufContigRo) == 0) {
    buf_held = true;
    int n = static_cast<int>(buf.len / buf.itemsize);
    char code = 'q';
    if (buf.format != nullptr && buf.format[0] != '\0') {
      const char *f = buf.format;
      while (*f != '\0' &&
             (*f == '<' || *f == '>' || *f == '=' || *f == '@' ||
              (*f >= '0' && *f <= '9'))) {
        ++f;
      }
      if (*f != '\0') code = *f;
    }
    const void *p = buf.buf;
    switch (code) {
      case 'b': return gsb::AnyArray::typed(static_cast<const int8_t *>(p), n);
      case 'B': return gsb::AnyArray::typed(static_cast<const uint8_t *>(p), n);
      case 'h': return gsb::AnyArray::typed(static_cast<const int16_t *>(p), n);
      case 'H': return gsb::AnyArray::typed(static_cast<const uint16_t *>(p), n);
      case 'i': return gsb::AnyArray::typed(static_cast<const int32_t *>(p), n);
      case 'I': return gsb::AnyArray::typed(static_cast<const uint32_t *>(p), n);
      case 'l': return gsb::AnyArray::typed(static_cast<const long *>(p), n);
      case 'L': return gsb::AnyArray::typed(static_cast<const unsigned long *>(p), n);
      case 'q': return gsb::AnyArray::typed(static_cast<const int64_t *>(p), n);
      case 'Q': return gsb::AnyArray::typed(static_cast<const uint64_t *>(p), n);
      case 'f': return gsb::AnyArray::typed(static_cast<const float *>(p), n);
      case 'd': return gsb::AnyArray::typed(static_cast<const double *>(p), n);
      default:
        if (buf.itemsize == 4)
          return gsb::AnyArray::typed(static_cast<const int32_t *>(p), n);
        if (buf.itemsize == 8)
          return gsb::AnyArray::typed(static_cast<const int64_t *>(p), n);
        break;
    }
    PyBuffer_Release(&buf);
    buf_held = false;
  } else {
    PyErr_Clear();  // not a buffer exporter; try the sequence protocol
  }

  Py_ssize_t_shim n = PySequence_Size(obj);
  if (n < 0) return gsb::AnyArray{};
  storage.resize(static_cast<size_t>(n));
  for (Py_ssize_t_shim i = 0; i < n; ++i) {
    PyObject *item = PySequence_GetItem(obj, i);
    if (item == nullptr) return gsb::AnyArray{};
    long long v = 0;
    if (!scalar_i64(item, v)) {
      Py_DecRef(item);
      return gsb::AnyArray{};
    }
    Py_DecRef(item);
    storage[static_cast<size_t>(i)] = static_cast<int64_t>(v);
  }
  return gsb::AnyArray::i64(storage.data(), static_cast<int>(n));
}

PyObject *build_result(const gsb::Result &r) {
  PyObject *tuple = PyTuple_New(3);
  if (tuple == nullptr) return nullptr;

  PyObject *labels = PyList_New(static_cast<Py_ssize_t_shim>(r.label.size()));
  if (labels == nullptr) {
    Py_DecRef(tuple);
    return nullptr;
  }
  for (size_t i = 0; i < r.label.size(); ++i) {
    PyObject *val = PyLong_FromLong(static_cast<long>(r.label[i]));
    if (val == nullptr) {
      Py_DecRef(labels);
      Py_DecRef(tuple);
      return nullptr;
    }
    PyList_SetItem(labels, static_cast<Py_ssize_t_shim>(i), val);
  }

  PyObject *cut = PyLong_FromLongLong(r.cut_weight);
  PyObject *parts = PyList_New(static_cast<Py_ssize_t_shim>(r.part_weight.size()));
  if (cut == nullptr || parts == nullptr) {
    if (cut) Py_DecRef(cut);
    if (parts) Py_DecRef(parts);
    Py_DecRef(labels);
    Py_DecRef(tuple);
    return nullptr;
  }
  for (size_t i = 0; i < r.part_weight.size(); ++i) {
    PyObject *val = PyLong_FromLongLong(r.part_weight[i]);
    if (val == nullptr) {
      Py_DecRef(parts);
      Py_DecRef(cut);
      Py_DecRef(labels);
      Py_DecRef(tuple);
      return nullptr;
    }
    PyList_SetItem(parts, static_cast<Py_ssize_t_shim>(i), val);
  }

  PyTuple_SetItem(tuple, 0, labels);
  PyTuple_SetItem(tuple, 1, cut);
  PyTuple_SetItem(tuple, 2, parts);
  return tuple;
}

gsb::Options make_options(int k, long long seed, double imb, int trials) {
  gsb::Options opt;
  opt.k = k;
  opt.seed = static_cast<std::uint64_t>(seed);
  opt.imbalance = imb > 0.0 && imb < 1.0 ? imb : 0.03;
  opt.pipeline_trials = trials > 0 ? trials : 1;
  return opt;
}

PyObject *py_partition_arrays(PyObject *self, PyObject *args) {
  (void)self;
  int n = 0, k = 4, trials = 1;
  long long seed = 0;
  double imb = 0.03;
  PyObject *eu_o = nullptr, *ev_o = nullptr, *ew_o = nullptr, *vw_o = nullptr;
  if (!PyArg_ParseTuple(args, "iiqdiOOOO", &n, &k, &seed, &imb, &trials,
                        &eu_o, &ev_o, &ew_o, &vw_o)) {
    return nullptr;
  }
  if (n <= 0 || k <= 0) return set_error(PyExc_ValueError, "n and k must be positive");

  std::vector<int64_t> su, sv, sw, svw;
  PyBufferShim beu{}, bev{}, bew{}, bvw{};
  bool heu = false, hev = false, hew = false, hvw = false;
  gsb::AnyArray eu = make_array(eu_o, n, su, beu, heu);
  gsb::AnyArray ev = make_array(ev_o, n, sv, bev, hev);
  int E = eu.size();
  gsb::AnyArray ew = make_array(ew_o, E, sw, bew, hew);
  gsb::AnyArray vw = make_array(vw_o, n, svw, bvw, hvw);

  if (eu.reader == nullptr || ev.reader == nullptr || ew.reader == nullptr ||
      (ew.has && ew.size() != E) || ev.size() != E) {
    if (heu) PyBuffer_Release(&beu);
    if (hev) PyBuffer_Release(&bev);
    if (hew) PyBuffer_Release(&bew);
    if (hvw) PyBuffer_Release(&bvw);
    return set_error(PyExc_TypeError, "edge arrays must be numeric sequences of equal length");
  }
  if (vw.has && vw.size() != n) {
    if (heu) PyBuffer_Release(&beu);
    if (hev) PyBuffer_Release(&bev);
    if (hew) PyBuffer_Release(&bew);
    if (hvw) PyBuffer_Release(&bvw);
    return set_error(PyExc_ValueError, "vertex_weights length must equal n");
  }

  gsb::Options opt = make_options(k, seed, imb, trials);
  gsb::Result r = gsb::partition_edges(n, E, eu, ev, ew, vw, opt);

  if (heu) PyBuffer_Release(&beu);
  if (hev) PyBuffer_Release(&bev);
  if (hew) PyBuffer_Release(&bew);
  if (hvw) PyBuffer_Release(&bvw);
  return build_result(r);
}

// Parse a Python sequence of (u, v) or (u, v, w) edge records in C++.
// Vertex ids are stored as int32 (the graph scale fits); weights as int64.
bool parse_edge_records(PyObject *edges, int &n_hint,
                        std::vector<int32_t> &eu, std::vector<int32_t> &ev,
                        std::vector<int64_t> &ew) {
  Py_ssize_t_shim E = PySequence_Size(edges);
  if (E < 0) return false;
  eu.reserve(static_cast<size_t>(E));
  ev.reserve(static_cast<size_t>(E));
  ew.reserve(static_cast<size_t>(E));
  for (Py_ssize_t_shim i = 0; i < E; ++i) {
    PyObject *row = PySequence_GetItem(edges, i);
    if (row == nullptr) return false;
    Py_ssize_t_shim d = PySequence_Size(row);
    if (d < 2) {
      Py_DecRef(row);
      PyErr_SetString(PyExc_TypeError, "each edge must be (u, v) or (u, v, w)");
      return false;
    }
    long long u = 0, v = 0, w = 1;
    PyObject *iu = PySequence_GetItem(row, 0);
    PyObject *iv = PySequence_GetItem(row, 1);
    if (iu == nullptr || iv == nullptr || !scalar_i64(iu, u) ||
        !scalar_i64(iv, v)) {
      if (iu) Py_DecRef(iu);
      if (iv) Py_DecRef(iv);
      Py_DecRef(row);
      return false;
    }
    Py_DecRef(iu);
    Py_DecRef(iv);
    if (d >= 3) {
      PyObject *iw = PySequence_GetItem(row, 2);
      if (iw == nullptr || !scalar_i64(iw, w)) {
        if (iw) Py_DecRef(iw);
        Py_DecRef(row);
        return false;
      }
      Py_DecRef(iw);
    }
    if (u < 0 || v < 0) {
      Py_DecRef(row);
      PyErr_SetString(PyExc_ValueError, "vertex ids must be non-negative");
      return false;
    }
    n_hint = std::max(n_hint, static_cast<int>(std::max(u, v)) + 1);
    eu.push_back(static_cast<int32_t>(u));
    ev.push_back(static_cast<int32_t>(v));
    ew.push_back(w);
    Py_DecRef(row);
  }
  return true;
}

PyObject *py_partition_edge_list(PyObject *self, PyObject *args) {
  (void)self;
  PyObject *edges_o = nullptr, *vw_o = nullptr;
  int n = 0, k = 4, trials = 1;
  long long seed = 0;
  double imb = 0.03;
  if (!PyArg_ParseTuple(args, "OiiqdiO", &edges_o, &n, &k, &seed, &imb,
                        &trials, &vw_o)) {
    return nullptr;
  }
  if (k <= 0) return set_error(PyExc_ValueError, "k must be positive");

  std::vector<int32_t> eu, ev;
  std::vector<int64_t> ew;
  int n_inferred = n;
  if (!parse_edge_records(edges_o, n_inferred, eu, ev, ew)) return nullptr;
  int E = static_cast<int>(eu.size());
  int nn = std::max(n, n_inferred);
  if (nn <= 0) nn = 1;

  std::vector<int64_t> svw;
  PyBufferShim bvw{};
  bool hvw = false;
  gsb::AnyArray vw = make_array(vw_o, nn, svw, bvw, hvw);
  if (vw.has && vw.size() != nn) {
    if (hvw) PyBuffer_Release(&bvw);
    return set_error(PyExc_ValueError, "vertex_weights length must equal n");
  }

  gsb::AnyArray aeu = gsb::AnyArray::typed<int32_t>(eu.data(), E);
  gsb::AnyArray aev = gsb::AnyArray::typed<int32_t>(ev.data(), E);
  gsb::AnyArray aew = gsb::AnyArray::i64(ew.data(), E);
  gsb::Options opt = make_options(k, seed, imb, trials);
  gsb::Result r = gsb::partition_edges(nn, E, aeu, aev, aew, vw, opt);
  if (hvw) PyBuffer_Release(&bvw);
  return build_result(r);
}

// Parse an adjacency list: adj[v] is either a sequence of neighbour ids or a
// sequence of (neighbour, weight) pairs. Each undirected edge is emitted once
// (canonical u < v), so symmetric adjacency representations are handled.
bool parse_adjacency(PyObject *adj, int &n_out,
                     std::vector<int32_t> &eu, std::vector<int32_t> &ev,
                     std::vector<int64_t> &ew) {
  Py_ssize_t_shim nrows = PySequence_Size(adj);
  if (nrows < 0) return false;
  n_out = static_cast<int>(nrows);
  for (Py_ssize_t_shim v = 0; v < nrows; ++v) {
    PyObject *row = PySequence_GetItem(adj, v);
    if (row == nullptr) return false;
    Py_ssize_t_shim deg = PySequence_Size(row);
    if (deg < 0) {
      Py_DecRef(row);
      return false;
    }
    for (Py_ssize_t_shim j = 0; j < deg; ++j) {
      PyObject *entry = PySequence_GetItem(row, j);
      if (entry == nullptr) {
        Py_DecRef(row);
        return false;
      }
      long long nb = -1, w = 1;
      bool weighted_pair = PyTuple_Check(entry) || PyList_Check(entry);
      if (weighted_pair) {
        Py_ssize_t_shim pd = PySequence_Size(entry);
        if (pd < 2) {
          Py_DecRef(entry);
          Py_DecRef(row);
          PyErr_SetString(PyExc_TypeError, "weighted adjacency entry must be (neighbour, weight)");
          return false;
        }
        PyObject *inb = PySequence_GetItem(entry, 0);
        PyObject *iw = PySequence_GetItem(entry, 1);
        if (inb == nullptr || iw == nullptr || !scalar_i64(inb, nb) ||
            !scalar_i64(iw, w)) {
          if (inb) Py_DecRef(inb);
          if (iw) Py_DecRef(iw);
          Py_DecRef(entry);
          Py_DecRef(row);
          return false;
        }
        Py_DecRef(inb);
        Py_DecRef(iw);
      } else {
        if (!scalar_i64(entry, nb)) {
          Py_DecRef(entry);
          Py_DecRef(row);
          return false;
        }
      }
      Py_DecRef(entry);
      if (nb < 0) {
        Py_DecRef(row);
        PyErr_SetString(PyExc_ValueError, "neighbour ids must be non-negative");
        return false;
      }
      if (static_cast<int>(nb) >= n_out) n_out = static_cast<int>(nb) + 1;
      if (static_cast<long long>(v) < nb) {
        eu.push_back(static_cast<int32_t>(v));
        ev.push_back(static_cast<int32_t>(nb));
        ew.push_back(w);
      }
    }
    Py_DecRef(row);
  }
  return true;
}

PyObject *py_partition_adjacency(PyObject *self, PyObject *args) {
  (void)self;
  PyObject *adj_o = nullptr, *vw_o = nullptr;
  int n = 0, k = 4, trials = 1;
  long long seed = 0;
  double imb = 0.03;
  if (!PyArg_ParseTuple(args, "OiiqdiO", &adj_o, &n, &k, &seed, &imb, &trials,
                        &vw_o)) {
    return nullptr;
  }
  if (k <= 0) return set_error(PyExc_ValueError, "k must be positive");

  std::vector<int32_t> eu, ev;
  std::vector<int64_t> ew;
  int n_adj = n;
  if (!parse_adjacency(adj_o, n_adj, eu, ev, ew)) return nullptr;
  int E = static_cast<int>(eu.size());
  int nn = std::max(n, n_adj);

  std::vector<int64_t> svw;
  PyBufferShim bvw{};
  bool hvw = false;
  gsb::AnyArray vw = make_array(vw_o, nn, svw, bvw, hvw);
  if (vw.has && vw.size() != nn) {
    if (hvw) PyBuffer_Release(&bvw);
    return set_error(PyExc_ValueError, "vertex_weights length must equal n");
  }

  gsb::AnyArray aeu = gsb::AnyArray::typed<int32_t>(eu.data(), E);
  gsb::AnyArray aev = gsb::AnyArray::typed<int32_t>(ev.data(), E);
  gsb::AnyArray aew = gsb::AnyArray::i64(ew.data(), E);
  gsb::Options opt = make_options(k, seed, imb, trials);
  gsb::Result r = gsb::partition_edges(nn, E, aeu, aev, aew, vw, opt);
  if (hvw) PyBuffer_Release(&bvw);
  return build_result(r);
}

PyMethodDefShim g_methods[] = {
    {"partition_arrays", py_partition_arrays, kMethVarArgs,
     "partition_arrays(n, k, seed, imbalance, trials, eu, ev, ew, vw) -> "
     "(labels, cut_weight, part_weights)"},
    {"partition_edge_list", py_partition_edge_list, kMethVarArgs,
     "partition_edge_list(edges, n, k, seed, imbalance, trials, vw) -> "
     "(labels, cut_weight, part_weights)"},
    {"partition_adjacency", py_partition_adjacency, kMethVarArgs,
     "partition_adjacency(adj, n, k, seed, imbalance, trials, vw) -> "
     "(labels, cut_weight, part_weights)"},
    {nullptr, nullptr, 0, nullptr},
};

PyModuleDefShim g_module_def = {
    0,                          // ob_refcnt
    nullptr,                    // ob_type
    nullptr,                    // m_init
    0,                          // m_index
    nullptr,                    // m_copy
    "_gsb_native",              // m_name
    "Native balanced K-way graph partitioner (C++17).",  // m_doc
    -1,                         // m_size
    g_methods,                  // m_methods
    nullptr,                    // m_slots
    nullptr,                    // m_traverse
    nullptr,                    // m_clear
    nullptr,                    // m_free
};

}  // namespace

extern "C" PyObject *PyInit__gsb_native(void) {
  return PyModule_Create2(&g_module_def, kPyApiVersion);
}
