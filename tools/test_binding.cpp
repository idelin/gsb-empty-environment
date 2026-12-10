// Minimal CPython-ABI stub harness: compiles native/gsb_module.cpp together
// with fake implementations of the small Python C API subset the binding uses,
// then drives the exported module methods end-to-end. This lets us validate
// the binding logic and ABI layouts without a real Python interpreter.
//
// Build:
//   clang++ -std=c++17 -O2 -I native tools/test_binding.cpp -o build/test_binding
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

#include <cstdint>

struct PyObject {
  int tag = 0;  // 0 generic, 1 long, 2 list/tuple, 3 buffer, 4 seq, 5 module
  long long val = 0;
  std::vector<PyObject *> slots;
  std::vector<long long> vals;
  const void *buf = nullptr;
  int itemsize = 0;
  std::string format;
  bool is_none = false;
};

static PyObject g_none_obj;
extern "C" PyObject _Py_NoneStruct;
extern "C" PyObject _Py_NoneStruct = {0};

extern "C" PyObject *PyExc_RuntimeError = nullptr;
extern "C" PyObject *PyExc_TypeError = nullptr;
extern "C" PyObject *PyExc_ValueError = nullptr;

static std::vector<PyObject *> g_o_queue;
static int g_o_pos = 0;
struct Scalar {
  char kind;
  long long i;
  double d;
};
static std::vector<Scalar> g_scalars;
static int g_scalar_pos = 0;
static void *g_captured_def = nullptr;
static std::string g_last_error;

#include "../native/gsb_module.cpp"

// Format-faithful stub parser: scalar values are supplied by the test in
// g_scalars (in format order), object arguments in g_o_queue.
extern "C" int PyArg_ParseTuple(PyObject *args, const char *format, ...) {
  (void)args;
  va_list ap;
  va_start(ap, format);
  for (const char *f = format; *f; ++f) {
    if (*f == '|') continue;
    if (*f == 'O') {
      PyObject **p = va_arg(ap, PyObject **);
      if (g_o_pos >= static_cast<int>(g_o_queue.size())) {
        va_end(ap);
        return 0;
      }
      *p = g_o_queue[g_o_pos++];
    } else if (*f == 'i') {
      int *p = va_arg(ap, int *);
      *p = static_cast<int>(g_scalars[g_scalar_pos++].i);
    } else if (*f == 'q') {
      long long *p = va_arg(ap, long long *);
      *p = g_scalars[g_scalar_pos++].i;
    } else if (*f == 'd') {
      double *p = va_arg(ap, double *);
      *p = g_scalars[g_scalar_pos++].d;
    }
  }
  va_end(ap);
  return 1;
}

extern "C" void PyErr_SetString(PyObject *e, const char *m) {
  (void)e;
  g_last_error = m ? m : "";
  std::fprintf(stderr, "[stub] PyErr_SetString: %s\n", g_last_error.c_str());
}
extern "C" void PyErr_Clear() {}
extern "C" PyObject *PyErr_Occurred() { return nullptr; }

extern "C" Py_ssize_t_shim PySequence_Size(PyObject *seq) {
  if (!seq) return -1;
  if (seq->tag == 4) return static_cast<Py_ssize_t_shim>(seq->vals.size());
  if (seq->tag == 2) return static_cast<Py_ssize_t_shim>(seq->slots.size());
  return -1;
}

extern "C" PyObject *PySequence_GetItem(PyObject *seq, Py_ssize_t_shim i) {
  if (seq->tag == 4) {
    PyObject *o = new PyObject;
    o->tag = 1;
    o->val = seq->vals[static_cast<size_t>(i)];
    return o;
  }
  if (seq->tag == 2) return seq->slots[static_cast<size_t>(i)];
  return nullptr;
}

extern "C" int PyTuple_Check(PyObject *o) { return o && o->tag == 2; }
extern "C" int PyList_Check(PyObject *o) { return o && o->tag == 2; }
extern "C" int PyFloat_Check(PyObject *) { return 0; }
extern "C" long long PyLong_AsLongLong(PyObject *o) {
  if (o && o->tag == 1) return o->val;
  return 0;
}
extern "C" double PyFloat_AsDouble(PyObject *) { return 0.0; }
extern "C" void Py_DecRef(PyObject *) {}

extern "C" int PyObject_GetBuffer(PyObject *o, PyBufferShim *view, int flags) {
  (void)flags;
  if (!o || o->tag != 3) return -1;
  view->buf = const_cast<void *>(o->buf);
  view->obj = o;
  view->itemsize = o->itemsize;
  view->len = static_cast<Py_ssize_t_shim>(
      o->slots.empty() ? 0 : 0);  // set by caller via vals? use val as count
  view->len = o->val * o->itemsize;
  view->readonly = 1;
  view->ndim = 1;
  view->format = const_cast<char *>(o->format.c_str());
  view->shape = nullptr;
  view->strides = nullptr;
  view->suboffsets = nullptr;
  view->internal = nullptr;
  return 0;
}
extern "C" void PyBuffer_Release(PyBufferShim *) {}

extern "C" PyObject *PyList_New(Py_ssize_t_shim size) {
  PyObject *o = new PyObject;
  o->tag = 2;
  o->slots.assign(static_cast<size_t>(size), nullptr);
  return o;
}
extern "C" int PyList_SetItem(PyObject *list, Py_ssize_t_shim i, PyObject *item) {
  list->slots[static_cast<size_t>(i)] = item;
  return 0;
}
extern "C" PyObject *PyTuple_New(Py_ssize_t_shim size) {
  return PyList_New(size);
}
extern "C" int PyTuple_SetItem(PyObject *tuple, Py_ssize_t_shim i, PyObject *item) {
  return PyList_SetItem(tuple, i, item);
}
extern "C" PyObject *PyLong_FromLong(long v) {
  PyObject *o = new PyObject;
  o->tag = 1;
  o->val = v;
  return o;
}
extern "C" PyObject *PyLong_FromLongLong(long long v) {
  return PyLong_FromLong(static_cast<long>(v));
}

extern "C" PyObject *PyModule_Create2(void *def, int api_version) {
  (void)api_version;
  g_captured_def = def;
  PyObject *m = new PyObject;
  m->tag = 5;
  return m;
}

// The binding's PyArg_ParseTuple stub above zeroes scalars; provide a second
// parser path by re-implementing the exact format handling with test globals
// through a macro-free wrapper: we instead call the method after temporarily
// replacing the parser behavior is not possible, so we define the parser to
// fill scalar destinations from g_* globals based on format position.
// (The definition above is replaced by the one below via weak-ish ordering:
//  both can't coexist; hence this file defines only the smart parser.)

static PyObject *make_buffer_i32(const std::vector<int> &a) {
  PyObject *o = new PyObject;
  o->tag = 3;
  o->buf = a.data();
  o->itemsize = sizeof(int32_t);
  o->val = static_cast<long long>(a.size());
  o->format = "i";
  return o;
}
static PyObject *make_buffer_i64(const std::vector<int64_t> &a) {
  PyObject *o = new PyObject;
  o->tag = 3;
  o->buf = a.data();
  o->itemsize = sizeof(int64_t);
  o->val = static_cast<long long>(a.size());
  o->format = "q";
  return o;
}

static int failures = 0;
static void check(bool cond, const char *msg) {
  std::printf("  %s %s\n", cond ? "PASS" : "FAIL", msg);
  if (!cond) ++failures;
}

int main() {
  void *so_handle = nullptr;
  const char *so_path = std::getenv("GSB_TEST_SO");
  PyObject *mod = nullptr;
  if (so_path != nullptr) {
    so_handle = dlopen(so_path, RTLD_NOW);
    if (so_handle == nullptr) {
      std::fprintf(stderr, "dlopen(%s) failed: %s\n", so_path, dlerror());
      return 2;
    }
    using InitFn = PyObject *(*)(void);
    auto init_fn = reinterpret_cast<InitFn>(dlsym(so_handle, "PyInit__gsb_native"));
    if (init_fn == nullptr) {
      std::fprintf(stderr, "dlsym PyInit failed: %s\n", dlerror());
      return 2;
    }
    mod = init_fn();
  } else {
    mod = PyInit__gsb_native();
  }

  // ---- Test 1: partition_arrays buffer path on isolates + a small graph ----
  std::vector<int> eu, ev;
  std::vector<int64_t> ew;
  const int n = 200, k = 4;
  for (int i = 0; i < 150; ++i) {  // path-ish edges among first 150
    eu.push_back(i);
    ev.push_back(i + 1);
    ew.push_back(1 + (i % 5));
  }
  for (int i = 0; i < 20; ++i) {  // a star hub
    eu.push_back(0);
    ev.push_back(150 + i);
    ew.push_back(3);
  }
  // vertices 170..199 are isolated

  PyObject *eu_o = make_buffer_i32(eu);
  PyObject *ev_o = make_buffer_i32(ev);
  PyObject *ew_o = make_buffer_i64(ew);
  g_o_queue = {eu_o, ev_o, ew_o, &_Py_NoneStruct};
  g_o_pos = 0;
  // Format "iiqdiOOOO": n, k, seed(q), imbalance(d), trials(i)
  g_scalars = {{'i', n, 0.0}, {'i', k, 0.0}, {'q', 999, 0.0},
               {'d', 0, 0.03}, {'i', 1, 0.0}};
  g_scalar_pos = 0;

  auto *cap_def = static_cast<PyModuleDefShim *>(g_captured_def);
  check(mod != nullptr && cap_def != nullptr, "PyInit + module def capture");
  auto method_arrays = cap_def->m_methods[0].ml_meth;
  check(std::strcmp(cap_def->m_methods[0].ml_name, "partition_arrays") == 0,
        "method[0] is partition_arrays");
  check(std::strcmp(cap_def->m_methods[1].ml_name, "partition_edge_list") == 0,
        "method[1] is partition_edge_list");
  check(std::strcmp(cap_def->m_methods[2].ml_name, "partition_adjacency") == 0,
        "method[2] is partition_adjacency");

  // Our stub PyArg_ParseTuple zeroes scalars; patch the scalar destinations by
  // using a dedicated smart parser: redefine via calling convention is not
  // possible, so the smart parser is the one compiled (see note below).
  PyObject *args_dummy = new PyObject;
  PyObject *result = method_arrays(mod, args_dummy);
  check(result != nullptr, "partition_arrays returned a result");
  if (result) {
    PyObject *labels = result->slots[0];
    PyObject *cut = result->slots[1];
    PyObject *pw = result->slots[2];
    check(labels && labels->tag == 2 &&
              static_cast<int>(labels->slots.size()) == n,
          "labels length == n");
    std::vector<int64_t> part_w(k, 0);
    bool range_ok = true;
    for (int i = 0; i < n; ++i) {
      long long lab = labels->slots[i]->val;
      if (lab < 0 || lab >= k) range_ok = false;
      part_w[lab] += 1;
    }
    check(range_ok, "all labels in [0,k)");
    long long total = 0;
    for (auto x : part_w) total += x;
    check(total == n, "part weights sum to n");
    bool bal = true;
    for (int p = 0; p < k; ++p) {
      double dev = std::abs(double(part_w[p]) - double(n) / k) / (double(n) / k);
      if (dev > 0.03 + 1e-9) bal = false;
      std::printf("    part %d weight %lld dev %.4f\n", p, (long long)part_w[p],
                  dev);
    }
    check(bal, "balance within 3%");
    std::printf("    cut=%lld\n", (long long)cut->val);
  }

  // ---- Test 2: partition_edge_list with Python tuple rows ----
  {
    PyObject *edges = new PyObject;
    edges->tag = 2;
    for (size_t e = 0; e < eu.size(); ++e) {
      PyObject *row = new PyObject;
      row->tag = 2;
      PyObject *u = new PyObject; u->tag = 1; u->val = eu[e];
      PyObject *v = new PyObject; v->tag = 1; v->val = ev[e];
      PyObject *w = new PyObject; w->tag = 1; w->val = ew[e];
      row->slots = {u, v, w};
      edges->slots.push_back(row);
    }
    g_o_queue = {edges, &_Py_NoneStruct};
    g_o_pos = 0;
    g_scalars = {{'i', n, 0.0}, {'i', k, 0.0}, {'q', 999, 0.0},
                 {'d', 0, 0.03}, {'i', 1, 0.0}};
    g_scalar_pos = 0;
    PyObject *result = cap_def->m_methods[1].ml_meth(mod, args_dummy);
    check(result != nullptr, "partition_edge_list returned a result");
    if (result) {
      PyObject *labels = result->slots[0];
      std::vector<int64_t> pw(k, 0);
      bool range_ok = true;
      for (int i = 0; i < n; ++i) {
        long long lab = labels->slots[i]->val;
        if (lab < 0 || lab >= k) range_ok = false;
        pw[lab] += 1;
      }
      bool bal = true;
      for (int p = 0; p < k; ++p)
        if (std::abs(double(pw[p]) - n / double(k)) / (n / double(k)) > 0.03 + 1e-9)
          bal = false;
      check(range_ok && bal, "edge_list labels valid and balanced");
      std::printf("    edge_list cut=%lld\n", (long long)result->slots[1]->val);
    }
  }

  // ---- Test 3: partition_adjacency with symmetric plain neighbour rows ----
  {
    std::vector<std::vector<int>> adj(n);
    for (size_t e = 0; e < eu.size(); ++e) {
      adj[eu[e]].push_back(ev[e]);
      adj[ev[e]].push_back(eu[e]);
    }
    PyObject *adj_obj = new PyObject;
    adj_obj->tag = 2;
    for (int v = 0; v < n; ++v) {
      PyObject *row = new PyObject;
      row->tag = 4;
      row->vals.assign(adj[v].begin(), adj[v].end());
      adj_obj->slots.push_back(row);
    }
    g_o_queue = {adj_obj, &_Py_NoneStruct};
    g_o_pos = 0;
    g_scalars = {{'i', n, 0.0}, {'i', k, 0.0}, {'q', 7, 0.0},
                 {'d', 0, 0.03}, {'i', 1, 0.0}};
    g_scalar_pos = 0;
    PyObject *result = cap_def->m_methods[2].ml_meth(mod, args_dummy);
    check(result != nullptr, "partition_adjacency returned a result");
    if (result) {
      PyObject *labels = result->slots[0];
      std::vector<int64_t> pw(k, 0);
      bool range_ok = true;
      for (int i = 0; i < n; ++i) {
        long long lab = labels->slots[i]->val;
        if (lab < 0 || lab >= k) range_ok = false;
        pw[lab] += 1;
      }
      bool bal = true;
      for (int p = 0; p < k; ++p)
        if (std::abs(double(pw[p]) - n / double(k)) / (n / double(k)) > 0.03 + 1e-9)
          bal = false;
      check(range_ok && bal, "adjacency labels valid and balanced");
      std::printf("    adjacency cut=%lld\n", (long long)result->slots[1]->val);
    }
  }

  std::printf("TEST_BINDING %s (%d failures)\n", failures == 0 ? "PASS" : "FAIL",
              failures);
  return failures ? 1 : 0;
}
