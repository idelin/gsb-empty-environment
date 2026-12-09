#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static PyObject *NoPerfectMatchingError;

#define TOL 1e-9
#define INF_COST (DBL_MAX / 16.0)

typedef struct {
    PyObject_HEAD
    int64_t n_rows;
    int64_t n_cols;
    int64_t flow;
    int cache_valid;
    long long full_solves;
    long long warm_solves;
    long long tie_solves;
    double *pot;
    int64_t *pot_len;
    int *match_row;
    int *owner_col;
    double *match_cost;
} MatcherObject;

typedef struct {
    double key;
    int node;
} HeapItem;

typedef struct {
    HeapItem *items;
    size_t len;
    size_t cap;
} Heap;

typedef struct {
    int cap;
    int next;
    int to;
    int from;
    int rev;
    int kind;
    int row;
    int col;
    int dir;
    double cost;
} Arc;

typedef struct {
    int n;
    Arc *arcs;
    int arc_len;
    int arc_cap;
    int *head;
    int *src_arc;
    int *edge_arc;
} ResidualGraph;

enum {
    KIND_SOURCE_ROW = 0,
    KIND_ROW_COL = 1,
    KIND_COL_SINK = 2
};

static int
is_tight(double value)
{
    return fabs(value) <= TOL;
}

static int
heap_init(Heap *h, size_t cap)
{
    h->items = (HeapItem *)PyMem_Malloc(cap * sizeof(HeapItem));
    if (h->items == NULL) {
        return -1;
    }
    h->len = 0;
    h->cap = cap;
    return 0;
}

static void
heap_free(Heap *h)
{
    PyMem_Free(h->items);
    h->items = NULL;
    h->len = h->cap = 0;
}

static int
heap_push(Heap *h, double key, int node)
{
    if (h->len == h->cap) {
        size_t next = h->cap * 2 + 16;
        HeapItem *items = (HeapItem *)PyMem_Realloc(h->items, next * sizeof(HeapItem));
        if (items == NULL) {
            return -1;
        }
        h->items = items;
        h->cap = next;
    }
    size_t i = h->len++;
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (h->items[parent].key <= key) {
            break;
        }
        h->items[i] = h->items[parent];
        i = parent;
    }
    h->items[i].key = key;
    h->items[i].node = node;
    return 0;
}

static HeapItem
heap_pop(Heap *h)
{
    HeapItem top = h->items[0];
    HeapItem last = h->items[--h->len];
    size_t i = 0;
    while (1) {
        size_t left = 2 * i + 1;
        size_t right = left + 1;
        if (left >= h->len) {
            break;
        }
        size_t child = left;
        if (right < h->len && h->items[right].key < h->items[left].key) {
            child = right;
        }
        if (last.key <= h->items[child].key) {
            break;
        }
        h->items[i] = h->items[child];
        i = child;
    }
    if (h->len) {
        h->items[i] = last;
    }
    return top;
}

static void
matcher_clear_cache(MatcherObject *self)
{
    self->cache_valid = 0;
    self->full_solves = 0;
    self->warm_solves = 0;
    self->tie_solves = 0;
    self->flow = 0;
    for (int64_t i = 0; i < self->n_rows; i++) {
        self->match_row[i] = -1;
        self->match_cost[i] = 0.0;
    }
    for (int64_t j = 0; j < self->n_cols; j++) {
        self->owner_col[j] = -1;
    }
    if (self->pot != NULL && self->pot_len != NULL) {
        int64_t n = self->n_rows + self->n_cols + 2;
        memset(self->pot, 0, (size_t)n * sizeof(double));
    }
}

static int
matcher_ensure(MatcherObject *self, int64_t n_rows, int64_t n_cols)
{
    int64_t n = n_rows + n_cols + 2;
    if (n < 2 || n > 10000000) {
        PyErr_SetString(PyExc_OverflowError, "graph is too large");
        return -1;
    }
    if (self->pot_len == NULL || *self->pot_len != n) {
        double *pot = (double *)PyMem_Realloc(self->pot, (size_t)n * sizeof(double));
        int64_t *len = (int64_t *)PyMem_Realloc(self->pot_len, sizeof(int64_t));
        int *mr = (int *)PyMem_Realloc(self->match_row, (size_t)n_rows * sizeof(int));
        int *oc = (int *)PyMem_Realloc(self->owner_col, (size_t)n_cols * sizeof(int));
        double *mc = (double *)PyMem_Realloc(self->match_cost, (size_t)n_rows * sizeof(double));
        if (pot == NULL || len == NULL || mr == NULL || oc == NULL || mc == NULL) {
            if (pot != NULL) self->pot = pot;
            if (len != NULL) self->pot_len = len;
            if (mr != NULL) self->match_row = mr;
            if (oc != NULL) self->owner_col = oc;
            if (mc != NULL) self->match_cost = mc;
            PyErr_NoMemory();
            return -1;
        }
        self->pot = pot;
        self->pot_len = len;
        self->match_row = mr;
        self->owner_col = oc;
        self->match_cost = mc;
        *len = n;
    }
    if (self->n_rows != n_rows || self->n_cols != n_cols) {
        self->n_rows = n_rows;
        self->n_cols = n_cols;
        matcher_clear_cache(self);
    }
    return 0;
}

static void
matcher_dealloc(MatcherObject *self)
{
    PyMem_Free(self->pot);
    PyMem_Free(self->pot_len);
    PyMem_Free(self->match_row);
    PyMem_Free(self->owner_col);
    PyMem_Free(self->match_cost);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *
matcher_new(PyTypeObject *type, PyObject *args, PyObject *kwds)
{
    (void)args;
    (void)kwds;
    MatcherObject *self = (MatcherObject *)type->tp_alloc(type, 0);
    if (self == NULL) {
        return NULL;
    }
    self->n_rows = 0;
    self->n_cols = 0;
    self->flow = 0;
    self->cache_valid = 0;
    self->full_solves = 0;
    self->warm_solves = 0;
    self->tie_solves = 0;
    self->pot = NULL;
    self->pot_len = NULL;
    self->match_row = NULL;
    self->owner_col = NULL;
    self->match_cost = NULL;
    return (PyObject *)self;
}

static int
buffer_int64(PyObject *obj, const int64_t **out, Py_ssize_t *count, int64_t **owned, Py_buffer *view)
{
    if (PyObject_GetBuffer(obj, view, PyBUF_CONTIG_RO) < 0) {
        return -1;
    }
    if (view->itemsize == 8) {
        *out = (const int64_t *)view->buf;
        *count = view->len / 8;
        *owned = NULL;
        return 0;
    }
    if (view->itemsize == 4) {
        Py_ssize_t n = view->len / 4;
        int64_t *buf = (int64_t *)PyMem_Malloc((size_t)n * sizeof(int64_t));
        if (buf == NULL) {
            PyBuffer_Release(view);
            PyErr_SetString(PyExc_RuntimeError, "residual graph capacity error (source)");
            return -1;
        }
        const int32_t *src = (const int32_t *)view->buf;
        for (Py_ssize_t i = 0; i < n; i++) {
            buf[i] = src[i];
        }
        *out = buf;
        *count = n;
        *owned = buf;
        return 0;
    }
    PyBuffer_Release(view);
    PyErr_SetString(PyExc_TypeError, "integer arrays must contain 32-bit or 64-bit items");
    return -1;
}

static int
buffer_double(PyObject *obj, const double **out, Py_ssize_t *count, Py_buffer *view)
{
    if (PyObject_GetBuffer(obj, view, PyBUF_CONTIG_RO) < 0) {
        return -1;
    }
    if (view->itemsize != 8) {
        PyBuffer_Release(view);
        PyErr_SetString(PyExc_TypeError, "cost data must contain float64 items");
        return -1;
    }
    *out = (const double *)view->buf;
    *count = view->len / 8;
    return 0;
}

static int
validate_csr(
    int64_t n_rows,
    int64_t n_cols,
    const int64_t *indptr,
    Py_ssize_t indptr_len,
    const int64_t *indices,
    Py_ssize_t nnz,
    const double *data,
    Py_ssize_t data_len
)
{
    if (n_rows < 0 || n_cols < 0) {
        PyErr_SetString(PyExc_ValueError, "dimensions must be non-negative");
        return -1;
    }
    if (indptr_len != n_rows + 1) {
        PyErr_SetString(PyExc_ValueError, "indptr length must equal n_rows + 1");
        return -1;
    }
    if (indptr[0] != 0 || indptr[n_rows] != nnz) {
        PyErr_SetString(PyExc_ValueError, "invalid CSR indptr");
        return -1;
    }
    if (data_len != nnz) {
        PyErr_SetString(PyExc_ValueError, "data length must match CSR indices");
        return -1;
    }
    for (int64_t i = 0; i < n_rows; i++) {
        if (indptr[i] > indptr[i + 1]) {
            PyErr_SetString(PyExc_ValueError, "CSR indptr must be non-decreasing");
            return -1;
        }
    }
    for (Py_ssize_t e = 0; e < nnz; e++) {
        if (indices[e] < 0 || indices[e] >= n_cols) {
            PyErr_SetString(PyExc_IndexError, "CSR column index out of range");
            return -1;
        }
        if (!isfinite(data[e]) || data[e] < 0.0) {
            PyErr_SetString(PyExc_ValueError, "costs must be finite and non-negative");
            return -1;
        }
    }
    return 0;
}

static int
find_edge_cost(
    int64_t row,
    int64_t col,
    const int64_t *indptr,
    const int64_t *indices,
    const double *data,
    double *out
)
{
    for (int64_t e = indptr[row]; e < indptr[row + 1]; e++) {
        if (indices[e] == col) {
            *out = data[e];
            return 0;
        }
    }
    return -1;
}

static int
warm_check(
    MatcherObject *self,
    const int64_t *indptr,
    const int64_t *indices,
    const double *data,
    Py_ssize_t nnz
)
{
    if (!self->cache_valid) {
        return 0;
    }
    int64_t R = self->n_rows;
    int64_t C = self->n_cols;
    int64_t K = R < C ? R : C;
    if (self->flow != K) {
        return 0;
    }
    int64_t S = 0;
    int64_t T = 1 + R + C;
    double *pot = self->pot;
    if (R <= C) {
        for (int64_t r = 0; r < R; r++) {
            if (self->match_row[r] < 0) {
                return 0;
            }
        }
    } else {
        for (int64_t c = 0; c < C; c++) {
            if (self->owner_col[c] < 0) {
                return 0;
            }
        }
    }
    for (int64_t r = 0; r < R; r++) {
        int found = self->match_row[r] < 0 ? 1 : 0;
        for (int64_t e = indptr[r]; e < indptr[r + 1]; e++) {
            int64_t c = indices[e];
            double cost = data[e];
            double reduced = cost + pot[1 + r] - pot[1 + R + c];
            if (self->match_row[r] == c) {
                found = 1;
                if (!is_tight(reduced)) {
                    return 0;
                }
                self->match_cost[r] = cost;
            } else if (reduced < -TOL) {
                return 0;
            }
        }
        if (!found) {
            return 0;
        }
        if (self->match_row[r] >= 0) {
            if (pot[1 + r] - pot[S] < -TOL) {
                return 0;
            }
        } else if (pot[S] - pot[1 + r] < -TOL) {
            return 0;
        }
    }
    for (int64_t c = 0; c < C; c++) {
        if (self->owner_col[c] >= 0) {
            if (pot[T] - pot[1 + R + c] < -TOL) {
                return 0;
            }
        } else if (pot[1 + R + c] - pot[T] < -TOL) {
            return 0;
        }
    }
    (void)nnz;
    return 1;
}

static int
solve_flow(
    MatcherObject *self,
    const int64_t *indptr,
    const int64_t *indices,
    const double *data,
    Py_ssize_t nnz
)
{
    int64_t R = self->n_rows;
    int64_t C = self->n_cols;
    int64_t K = R < C ? R : C;
    int64_t V = R + C + 2;
    int64_t S = 0;
    int64_t T = 1 + R + C;
    double *pot = self->pot;
    int *match_row = self->match_row;
    int *owner_col = self->owner_col;
    double *match_cost = self->match_cost;

    memset(pot, 0, (size_t)V * sizeof(double));
    for (int64_t r = 0; r < R; r++) {
        match_row[r] = -1;
        match_cost[r] = 0.0;
    }
    for (int64_t c = 0; c < C; c++) {
        owner_col[c] = -1;
    }
    self->flow = 0;
    self->cache_valid = 0;
    self->full_solves++;

    if (K == 0) {
        self->flow = 0;
        self->cache_valid = 1;
        return 0;
    }

    double *dist = (double *)PyMem_Malloc((size_t)V * sizeof(double));
    int *prev = (int *)PyMem_Malloc((size_t)V * sizeof(int));
    double *prev_cost = (double *)PyMem_Malloc((size_t)V * sizeof(double));
    int *path = (int *)PyMem_Malloc((size_t)(2 * K + 4) * sizeof(int));
    Heap heap;
    if (dist == NULL || prev == NULL || prev_cost == NULL || path == NULL ||
        heap_init(&heap, (size_t)(V + 2 * nnz + 16)) < 0) {
        PyMem_Free(dist);
        PyMem_Free(prev);
        PyMem_Free(prev_cost);
        PyMem_Free(path);
        PyErr_NoMemory();
        return -1;
    }

    for (int64_t iter = 0; iter < K; iter++) {
        for (int64_t v = 0; v < V; v++) {
            dist[v] = INF_COST;
            prev[v] = -1;
            prev_cost[v] = 0.0;
        }
        heap.len = 0;
        dist[S] = 0.0;
        if (heap_push(&heap, 0.0, (int)S) < 0) {
            goto memory_error;
        }
        while (heap.len) {
            HeapItem item = heap_pop(&heap);
            int u = item.node;
            if (item.key != dist[u]) {
                continue;
            }
            if (dist[T] < INF_COST / 2 && item.key > dist[T]) {
                break;
            }
            if (u == 0) {
                for (int64_t r = 0; r < R; r++) {
                    if (match_row[r] < 0) {
                        double reduced = pot[S] - pot[1 + r];
                        if (reduced < -TOL) {
                            continue;
                        }
                        if (reduced < 0.0) reduced = 0.0;
                        double nd = dist[S] + reduced;
                        int v = (int)(1 + r);
                        if (nd < dist[v]) {
                            dist[v] = nd;
                            prev[v] = (int)S;
                            prev_cost[v] = 0.0;
                            if (heap_push(&heap, nd, v) < 0) goto memory_error;
                        }
                    }
                }
                continue;
            }
            if (u == T) {
                for (int64_t c = 0; c < C; c++) {
                    if (owner_col[c] < 0) {
                        continue;
                    }
                    double reduced = pot[T] - pot[1 + R + c];
                    if (reduced < -TOL) {
                        continue;
                    }
                    if (reduced < 0.0) reduced = 0.0;
                    double nd = dist[T] + reduced;
                    int v = (int)(1 + R + c);
                    if (nd < dist[v]) {
                        dist[v] = nd;
                        prev[v] = (int)T;
                        prev_cost[v] = 0.0;
                        if (heap_push(&heap, nd, v) < 0) goto memory_error;
                    }
                }
                continue;
            }
            if (u >= 1 && u <= R) {
                int64_t r = u - 1;
                int64_t matched = match_row[r];
                for (int64_t e = indptr[r]; e < indptr[r + 1]; e++) {
                    int64_t c = indices[e];
                    if (c == matched) {
                        continue;
                    }
                    double reduced = data[e] + pot[1 + r] - pot[1 + R + c];
                    if (reduced < -TOL) {
                        continue;
                    }
                    if (reduced < 0.0) reduced = 0.0;
                    double nd = dist[u] + reduced;
                    int v = (int)(1 + R + c);
                    if (nd < dist[v]) {
                        dist[v] = nd;
                        prev[v] = u;
                        prev_cost[v] = data[e];
                        if (heap_push(&heap, nd, v) < 0) goto memory_error;
                    }
                }
                continue;
            }
            if (u >= 1 + R && u < T) {
                int64_t c = u - 1 - R;
                int64_t owner = owner_col[c];
                if (owner >= 0) {
                    double reduced = -match_cost[owner] + pot[u] - pot[1 + owner];
                    if (reduced < -TOL) {
                        continue;
                    }
                    if (reduced < 0.0) reduced = 0.0;
                    double nd = dist[u] + reduced;
                    int v = (int)(1 + owner);
                    if (nd < dist[v]) {
                        dist[v] = nd;
                        prev[v] = u;
                        prev_cost[v] = 0.0;
                        if (heap_push(&heap, nd, v) < 0) goto memory_error;
                    }
                } else {
                    double reduced = pot[u] - pot[T];
                    if (reduced < -TOL) {
                        continue;
                    }
                    if (reduced < 0.0) reduced = 0.0;
                    double nd = dist[u] + reduced;
                    if (nd < dist[T]) {
                        dist[T] = nd;
                        prev[T] = u;
                        prev_cost[T] = 0.0;
                        if (heap_push(&heap, nd, (int)T) < 0) goto memory_error;
                    }
                }
            }
        }
        if (prev[T] < 0) {
            PyMem_Free(dist);
            PyMem_Free(prev);
            PyMem_Free(prev_cost);
            PyMem_Free(path);
            heap_free(&heap);
            self->cache_valid = 0;
            PyErr_SetString(NoPerfectMatchingError, "no complete matching exists");
            return -1;
        }
        double D = dist[T];
        for (int64_t v = 0; v < V; v++) {
            pot[v] += dist[v] < D ? dist[v] : D;
        }
        int64_t len = 0;
        int cur = (int)T;
        while (cur != -1 && len < 2 * K + 4) {
            path[len++] = cur;
            if (cur == S) {
                break;
            }
            cur = prev[cur];
        }
        if (cur != S) {
            PyMem_Free(dist);
            PyMem_Free(prev);
            PyMem_Free(prev_cost);
            PyMem_Free(path);
            heap_free(&heap);
            PyErr_SetString(PyExc_RuntimeError, "failed to reconstruct augmenting path");
            return -1;
        }
        for (int64_t i = 0; i < len / 2; i++) {
            int tmp = path[i];
            path[i] = path[len - 1 - i];
            path[len - 1 - i] = tmp;
        }
        for (int64_t i = 0; i + 1 < len; i++) {
            int a = path[i];
            int b = path[i + 1];
            if (a >= 1 && a <= R && b >= 1 + R && b < T) {
                int64_t r = a - 1;
                int64_t c = b - 1 - R;
                match_row[r] = (int)c;
                owner_col[c] = (int)r;
                match_cost[r] = prev_cost[b];
            } else if (a >= 1 + R && a < T && b >= 1 && b <= R) {
                int64_t r = b - 1;
                int64_t c = a - 1 - R;
                if (owner_col[c] == r) {
                    owner_col[c] = -1;
                }
                if (match_row[r] == c) {
                    match_row[r] = -1;
                    match_cost[r] = 0.0;
                }
            }
        }
        self->flow++;
    }
    self->cache_valid = 1;
    PyMem_Free(dist);
    PyMem_Free(prev);
    PyMem_Free(prev_cost);
    PyMem_Free(path);
    heap_free(&heap);
    return 0;

memory_error:
    PyMem_Free(dist);
    PyMem_Free(prev);
    PyMem_Free(prev_cost);
    PyMem_Free(path);
    heap_free(&heap);
    self->cache_valid = 0;
    PyErr_NoMemory();
    return -1;
}

static int
graph_add_pair(
    ResidualGraph *g,
    int from,
    int to,
    int forward_cap,
    int reverse_cap,
    int kind,
    int row,
    int col,
    int is_forward_tight,
    int is_reverse_tight,
    double cost,
    int *forward_index,
    int *reverse_index
)
{
    if (g->arc_len + 2 > g->arc_cap) {
        return -1;
    }
    int fi = g->arc_len++;
    int ri = g->arc_len++;
    Arc *a = &g->arcs[fi];
    Arc *b = &g->arcs[ri];
    a->cap = is_forward_tight ? forward_cap : 0;
    a->to = to;
    a->from = from;
    a->rev = ri;
    a->next = g->head[from];
    a->kind = kind;
    a->row = row;
    a->col = col;
    a->dir = 1;
    a->cost = cost;
    b->cap = is_reverse_tight ? reverse_cap : 0;
    b->to = from;
    b->from = to;
    b->rev = fi;
    b->next = g->head[to];
    b->kind = kind;
    b->row = row;
    b->col = col;
    b->dir = -1;
    b->cost = cost;
    g->head[from] = fi;
    g->head[to] = ri;
    if (forward_index) *forward_index = fi;
    if (reverse_index) *reverse_index = ri;
    return 0;
}

static void
graph_free(ResidualGraph *g)
{
    PyMem_Free(g->arcs);
    PyMem_Free(g->head);
    PyMem_Free(g->src_arc);
    PyMem_Free(g->edge_arc);
    memset(g, 0, sizeof(*g));
}

static int
graph_build(
    ResidualGraph *g,
    MatcherObject *self,
    const int64_t *indptr,
    const int64_t *indices,
    const double *data,
    Py_ssize_t nnz
)
{
    int64_t R = self->n_rows;
    int64_t C = self->n_cols;
    int64_t V = R + C + 2;
    int64_t S = 0;
    int64_t T = 1 + R + C;
    double *pot = self->pot;
    int *match_row = self->match_row;
    int *owner_col = self->owner_col;
    int64_t cap = 2 * (R + C + nnz) + 4;
    memset(g, 0, sizeof(*g));
    g->n = (int)V;
    g->arc_cap = (int)cap;
    g->arcs = (Arc *)PyMem_Malloc((size_t)cap * sizeof(Arc));
    g->head = (int *)PyMem_Malloc((size_t)V * sizeof(int));
    g->src_arc = (int *)PyMem_Malloc((size_t)(R ? R : 1) * sizeof(int));
    g->edge_arc = (int *)PyMem_Malloc((size_t)(nnz ? nnz : 1) * sizeof(int));
    if (g->arcs == NULL || g->head == NULL || g->src_arc == NULL || g->edge_arc == NULL) {
        graph_free(g);
        PyErr_NoMemory();
        return -1;
    }
    for (int64_t v = 0; v < V; v++) {
        g->head[v] = -1;
    }
    for (int64_t r = 0; r < R; r++) {
        int matched = match_row[r] >= 0;
        double fwd = pot[S] - pot[1 + r];
        double rev = pot[1 + r] - pot[S];
        if (graph_add_pair(
                g, (int)S, (int)(1 + r),
                matched ? 0 : 1, matched ? 1 : 0,
                KIND_SOURCE_ROW, (int)r, -1,
                !matched && is_tight(fwd), matched && is_tight(rev),
                0.0, &g->src_arc[r], NULL) < 0) {
            graph_free(g);
            PyErr_NoMemory();
            return -1;
        }
    }
    for (int64_t r = 0; r < R; r++) {
        for (int64_t e = indptr[r]; e < indptr[r + 1]; e++) {
            int64_t c = indices[e];
            double cost = data[e];
            double fwd = cost + pot[1 + r] - pot[1 + R + c];
            double rev = -cost + pot[1 + R + c] - pot[1 + r];
            int matched = match_row[r] == c;
            if (graph_add_pair(
                    g, (int)(1 + r), (int)(1 + R + c),
                    matched ? 0 : 1, matched ? 1 : 0,
                    KIND_ROW_COL, (int)r, (int)c,
                    !matched && is_tight(fwd), matched && is_tight(rev),
                    cost, &g->edge_arc[e], NULL) < 0) {
                graph_free(g);
                PyErr_SetString(PyExc_RuntimeError, "residual graph capacity error (edge)");
                return -1;
            }
        }
    }
    for (int64_t c = 0; c < C; c++) {
        int matched = owner_col[c] >= 0;
        double fwd = pot[1 + R + c] - pot[T];
        double rev = pot[T] - pot[1 + R + c];
        if (graph_add_pair(
                g, (int)(1 + R + c), (int)T,
                matched ? 0 : 1, matched ? 1 : 0,
                KIND_COL_SINK, -1, (int)c,
                !matched && is_tight(fwd), matched && is_tight(rev),
                0.0, NULL, NULL) < 0) {
            graph_free(g);
            PyErr_SetString(PyExc_RuntimeError, "residual graph capacity error (sink)");
            return -1;
        }
    }
    return 0;
}

static int
graph_push_arc(ResidualGraph *g, MatcherObject *self, int arc_index)
{
    Arc *a = &g->arcs[arc_index];
    Arc *b = &g->arcs[a->rev];
    if (a->cap <= 0) {
        return -1;
    }
    a->cap--;
    b->cap++;
    if (a->kind == KIND_ROW_COL) {
        if (a->dir == 1) {
            self->match_row[a->row] = a->col;
            self->owner_col[a->col] = a->row;
            self->match_cost[a->row] = a->cost;
        } else {
            if (self->owner_col[a->col] == a->row) {
                self->owner_col[a->col] = -1;
            }
            if (self->match_row[a->row] == a->col) {
                self->match_row[a->row] = -1;
                self->match_cost[a->row] = 0.0;
            }
        }
    }
    return 0;
}

static int
graph_force_arc(
    ResidualGraph *g,
    MatcherObject *self,
    int arc_index,
    int *queue,
    int *pred_node,
    int *pred_arc,
    int *path_arcs
)
{
    Arc *e = &g->arcs[arc_index];
    if (e->cap <= 0) {
        return 0;
    }
    int start = e->to;
    int target = e->from;
    e->cap = 0;
    for (int i = 0; i < g->n; i++) {
        pred_node[i] = -1;
    }
    int qh = 0, qt = 0;
    queue[qt++] = start;
    pred_node[start] = start;
    while (qh < qt) {
        int u = queue[qh++];
        if (u == target) {
            break;
        }
        for (int a = g->head[u]; a != -1; a = g->arcs[a].next) {
            if (g->arcs[a].cap <= 0) {
                continue;
            }
            int v = g->arcs[a].to;
            if (pred_node[v] == -1) {
                pred_node[v] = u;
                pred_arc[v] = a;
                queue[qt++] = v;
            }
        }
    }
    if (pred_node[target] == -1) {
        e->cap = 1;
        return 0;
    }
    int count = 0;
    int cur = target;
    while (cur != start) {
        path_arcs[count++] = pred_arc[cur];
        cur = pred_node[cur];
    }
    e->cap = 1;
    if (graph_push_arc(g, self, arc_index) < 0) {
        e->cap = 1;
        PyErr_SetString(PyExc_RuntimeError, "forced residual arc had no capacity");
        return -1;
    }
    for (int i = count - 1; i >= 0; i--) {
        if (graph_push_arc(g, self, path_arcs[i]) < 0) {
            PyErr_SetString(PyExc_RuntimeError, "residual path arc had no capacity");
            return -1;
        }
    }
    return 1;
}

static int
graph_cycle_dfs(ResidualGraph *g, int u, unsigned char *color)
{
    color[u] = 1;
    for (int a = g->head[u]; a != -1; a = g->arcs[a].next) {
        if (g->arcs[a].cap <= 0) {
            continue;
        }
        int v = g->arcs[a].to;
        if (color[v] == 1) {
            return 1;
        }
        if (color[v] == 0 && graph_cycle_dfs(g, v, color)) {
            return 1;
        }
    }
    color[u] = 2;
    return 0;
}

static int
graph_has_cycle(ResidualGraph *g)
{
    unsigned char *color = (unsigned char *)PyMem_Calloc((size_t)g->n, 1);
    if (color == NULL) {
        PyErr_NoMemory();
        return -1;
    }
    int found = 0;
    for (int v = 0; v < g->n && !found; v++) {
        if (color[v] == 0) {
            found = graph_cycle_dfs(g, v, color);
        }
    }
    PyMem_Free(color);
    return found;
}

static void
graph_fix_both(ResidualGraph *g, int forward_index)
{
    g->arcs[forward_index].cap = 0;
    g->arcs[g->arcs[forward_index].rev].cap = 0;
}

static int
canonicalize(
    MatcherObject *self,
    const int64_t *indptr,
    const int64_t *indices,
    const double *data,
    Py_ssize_t nnz
)
{
    int64_t R = self->n_rows;
    int64_t C = self->n_cols;
    int64_t V = R + C + 2;
    ResidualGraph g;
    if (graph_build(&g, self, indptr, indices, data, nnz) < 0) {
        return -1;
    }
    int cycle = graph_has_cycle(&g);
    if (cycle <= 0) {
        graph_free(&g);
        return cycle;
    }
    self->tie_solves++;

    int *queue = (int *)PyMem_Malloc((size_t)V * sizeof(int));
    int *pred_node = (int *)PyMem_Malloc((size_t)V * sizeof(int));
    int *pred_arc = (int *)PyMem_Malloc((size_t)V * sizeof(int));
    int *path_arcs = (int *)PyMem_Malloc((size_t)V * sizeof(int));
    if (queue == NULL || pred_node == NULL || pred_arc == NULL || path_arcs == NULL) {
        PyMem_Free(queue);
        PyMem_Free(pred_node);
        PyMem_Free(pred_arc);
        PyMem_Free(path_arcs);
        graph_free(&g);
        PyErr_NoMemory();
        return -1;
    }

    for (int64_t r = 0; r < R; r++) {
        int fi = g.src_arc[r];
        int ri = g.arcs[fi].rev;
        if (self->match_row[r] >= 0) {
            g.arcs[ri].cap = 0;
            g.arcs[fi].cap = 0;
            continue;
        }
        int forced = graph_force_arc(&g, self, fi, queue, pred_node, pred_arc, path_arcs);
        if (forced < 0) {
            goto fail;
        }
        if (forced) {
            g.arcs[fi].cap = 0;
            g.arcs[ri].cap = 0;
        } else {
            g.arcs[fi].cap = 0;
            g.arcs[ri].cap = 0;
        }
    }

    for (int64_t r = 0; r < R; r++) {
        if (self->match_row[r] < 0) {
            continue;
        }
        int chosen = -1;
        int chosen_arc = -1;
        for (int64_t e = indptr[r]; e < indptr[r + 1]; e++) {
            int64_t c = indices[e];
            int fi = g.edge_arc[e];
            if (self->match_row[r] == c) {
                chosen = (int)c;
                chosen_arc = fi;
                break;
            }
            if (g.arcs[fi].cap <= 0) {
                continue;
            }
            int forced = graph_force_arc(&g, self, fi, queue, pred_node, pred_arc, path_arcs);
            if (forced < 0) {
                goto fail;
            }
            if (forced) {
                chosen = (int)c;
                chosen_arc = fi;
                break;
            }
        }
        if (chosen < 0 || self->match_row[r] != chosen) {
            PyMem_Free(queue);
            PyMem_Free(pred_node);
            PyMem_Free(pred_arc);
            PyMem_Free(path_arcs);
            graph_free(&g);
            PyErr_SetString(PyExc_RuntimeError, "canonical matching reconstruction failed");
            return -1;
        }
        graph_fix_both(&g, chosen_arc);
    }

    PyMem_Free(queue);
    PyMem_Free(pred_node);
    PyMem_Free(pred_arc);
    PyMem_Free(path_arcs);
    graph_free(&g);
    return 0;

fail:
    PyMem_Free(queue);
    PyMem_Free(pred_node);
    PyMem_Free(pred_arc);
    PyMem_Free(path_arcs);
    graph_free(&g);
    if (!PyErr_Occurred()) {
        PyErr_SetString(PyExc_RuntimeError, "canonical residual operation failed");
    }
    return -1;
}

static PyObject *
matcher_solve(MatcherObject *self, PyObject *args)
{
    long long n_rows_ll, n_cols_ll;
    PyObject *indptr_obj;
    PyObject *indices_obj;
    PyObject *data_obj;
    if (!PyArg_ParseTuple(args, "LLOOO", &n_rows_ll, &n_cols_ll, &indptr_obj, &indices_obj, &data_obj)) {
        return NULL;
    }
    if (n_rows_ll < 0 || n_cols_ll < 0) {
        PyErr_SetString(PyExc_ValueError, "dimensions must be non-negative");
        return NULL;
    }
    Py_buffer indptr_view = {0};
    Py_buffer indices_view = {0};
    Py_buffer data_view = {0};
    const int64_t *indptr = NULL;
    const int64_t *indices = NULL;
    int64_t *owned_indptr = NULL;
    int64_t *owned_indices = NULL;
    const double *data = NULL;
    Py_ssize_t indptr_len = 0;
    Py_ssize_t nnz = 0;
    Py_ssize_t data_len = 0;
    PyObject *result = NULL;
    int ptr_view = 0, idx_view = 0, data_view_ok = 0;
    if (buffer_int64(indptr_obj, &indptr, &indptr_len, &owned_indptr, &indptr_view) < 0) {
        return NULL;
    }
    ptr_view = 1;
    if (buffer_int64(indices_obj, &indices, &nnz, &owned_indices, &indices_view) < 0) {
        PyBuffer_Release(&indptr_view);
        PyMem_Free(owned_indptr);
        return NULL;
    }
    idx_view = 1;
    if (buffer_double(data_obj, &data, &data_len, &data_view) < 0) {
        PyBuffer_Release(&indptr_view);
        PyBuffer_Release(&indices_view);
        PyMem_Free(owned_indptr);
        PyMem_Free(owned_indices);
        return NULL;
    }
    data_view_ok = 1;
    if (validate_csr(
            n_rows_ll, n_cols_ll, indptr, indptr_len, indices, nnz, data, data_len) < 0) {
        goto done;
    }
    if (matcher_ensure(self, n_rows_ll, n_cols_ll) < 0) {
        goto done;
    }
    int warm = warm_check(self, indptr, indices, data, nnz);
    if (!warm) {
        if (solve_flow(self, indptr, indices, data, nnz) < 0) {
            goto done;
        }
    } else {
        self->warm_solves++;
    }
    if (canonicalize(self, indptr, indices, data, nnz) < 0) {
        goto done;
    }
    int64_t R = self->n_rows;
    int64_t C = self->n_cols;
    PyObject *rows = PyList_New(0);
    PyObject *cols = PyList_New(0);
    if (rows == NULL || cols == NULL) {
        Py_XDECREF(rows);
        Py_XDECREF(cols);
        goto done;
    }
    double total = 0.0;
    for (int64_t r = 0; r < R; r++) {
        int64_t c = self->match_row[r];
        if (c < 0) {
            continue;
        }
        if (c < 0 || c >= C) {
            Py_DECREF(rows);
            Py_DECREF(cols);
            PyErr_SetString(PyExc_RuntimeError, "internal matching index error");
            goto done;
        }
        PyObject *ri = PyLong_FromLongLong(r);
        PyObject *ci = PyLong_FromLongLong(c);
        if (ri == NULL || ci == NULL || PyList_Append(rows, ri) < 0 || PyList_Append(cols, ci) < 0) {
            Py_XDECREF(ri);
            Py_XDECREF(ci);
            Py_DECREF(rows);
            Py_DECREF(cols);
            goto done;
        }
        Py_DECREF(ri);
        Py_DECREF(ci);
        total += self->match_cost[r];
    }
    PyObject *cost = PyFloat_FromDouble(total);
    if (cost == NULL) {
        Py_DECREF(rows);
        Py_DECREF(cols);
        goto done;
    }
    result = PyTuple_Pack(3, rows, cols, cost);
    Py_DECREF(rows);
    Py_DECREF(cols);
    Py_DECREF(cost);

done:
    if (data_view_ok) PyBuffer_Release(&data_view);
    if (idx_view) PyBuffer_Release(&indices_view);
    if (ptr_view) PyBuffer_Release(&indptr_view);
    PyMem_Free(owned_indptr);
    PyMem_Free(owned_indices);
    return result;
}

static PyObject *
matcher_reset(MatcherObject *self, PyObject *Py_UNUSED(ignored))
{
    matcher_clear_cache(self);
    Py_RETURN_NONE;
}

static PyObject *
matcher_cache_info(MatcherObject *self, PyObject *Py_UNUSED(ignored))
{
    return Py_BuildValue("{s:L,s:L,s:L,s:i,s:L,s:L,s:L}", "n_rows", (long long)self->n_rows,
                         "n_cols", (long long)self->n_cols,
                         "flow", (long long)self->flow, "valid", self->cache_valid,
                         "full_solves", self->full_solves,
                         "warm_solves", self->warm_solves,
                         "tie_solves", self->tie_solves);
}

static PyObject *
matcher_debug_state(MatcherObject *self, PyObject *Py_UNUSED(ignored))
{
    PyObject *pot = PyList_New(0);
    PyObject *row = PyList_New(0);
    PyObject *owner = PyList_New(0);
    if (pot == NULL || row == NULL || owner == NULL) {
        Py_XDECREF(pot);
        Py_XDECREF(row);
        Py_XDECREF(owner);
        return NULL;
    }
    int64_t n = self->n_rows + self->n_cols + 2;
    for (int64_t i = 0; i < n; i++) {
        PyObject *v = PyFloat_FromDouble(self->pot ? self->pot[i] : 0.0);
        if (v == NULL || PyList_Append(pot, v) < 0) {
            Py_XDECREF(v);
            Py_DECREF(pot);
            Py_DECREF(row);
            Py_DECREF(owner);
            return NULL;
        }
        Py_DECREF(v);
    }
    for (int64_t i = 0; i < self->n_rows; i++) {
        PyObject *v = PyLong_FromLong(self->match_row ? self->match_row[i] : -1);
        if (v == NULL || PyList_Append(row, v) < 0) {
            Py_XDECREF(v);
            Py_DECREF(pot);
            Py_DECREF(row);
            Py_DECREF(owner);
            return NULL;
        }
        Py_DECREF(v);
    }
    for (int64_t i = 0; i < self->n_cols; i++) {
        PyObject *v = PyLong_FromLong(self->owner_col ? self->owner_col[i] : -1);
        if (v == NULL || PyList_Append(owner, v) < 0) {
            Py_XDECREF(v);
            Py_DECREF(pot);
            Py_DECREF(row);
            Py_DECREF(owner);
            return NULL;
        }
        Py_DECREF(v);
    }
    PyObject *result = Py_BuildValue("(OOO)", pot, row, owner);
    Py_DECREF(pot);
    Py_DECREF(row);
    Py_DECREF(owner);
    return result;
}

static PyMethodDef matcher_methods[] = {
    {"solve", (PyCFunction)matcher_solve, METH_VARARGS,
     "Solve a CSR sparse non-negative cost matrix, reusing the previous dual solution."},
    {"reset", (PyCFunction)matcher_reset, METH_NOARGS, "Discard cached dual and matching state."},
    {"cache_info", (PyCFunction)matcher_cache_info, METH_NOARGS, "Return cache state."},
    {"debug_state", (PyCFunction)matcher_debug_state, METH_NOARGS, "Return dual and matching state."},
    {NULL, NULL, 0, NULL}
};

static PyTypeObject MatcherType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "_sparse_matching.Matcher",
    .tp_basicsize = sizeof(MatcherObject),
    .tp_dealloc = (destructor)matcher_dealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Incremental exact sparse bipartite min-cost matching engine.",
    .tp_methods = matcher_methods,
    .tp_new = matcher_new,
};

static PyModuleDef module_def = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_sparse_matching",
    .m_doc = "Compiled sparse assignment engine.",
    .m_size = -1,
};

PyMODINIT_FUNC
PyInit__sparse_matching(void)
{
    if (PyType_Ready(&MatcherType) < 0) {
        return NULL;
    }
    PyObject *m = PyModule_Create(&module_def);
    if (m == NULL) {
        return NULL;
    }
    NoPerfectMatchingError = PyErr_NewException(
        "_sparse_matching.NoPerfectMatchingError", NULL, NULL);
    if (NoPerfectMatchingError == NULL) {
        Py_DECREF(m);
        return NULL;
    }
    Py_INCREF(NoPerfectMatchingError);
    PyModule_AddObject(m, "NoPerfectMatchingError", NoPerfectMatchingError);
    Py_INCREF(&MatcherType);
    if (PyModule_AddObject(m, "Matcher", (PyObject *)&MatcherType) < 0) {
        Py_DECREF(&MatcherType);
        Py_DECREF(m);
        return NULL;
    }
    return m;
}

