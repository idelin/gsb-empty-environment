/*
 * CPython extension glue for the mc_dtw multichannel DTW kernel.
 *
 * All sequence data is read through the Py_buffer buffer protocol: inputs
 * are never copied by the glue. The numeric kernel lives in dtw_core.c
 * (pure C11, no Python dependency). The cost-only batch path evaluates
 * unordered pairs on a small pthreads pool; worker threads touch only
 * the C kernel and caller-owned output arrays (the GIL is released).
 */
#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include "dtw_core.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Py_buffer buf;
    const void *ptr;
    int n;
    int is_f32;
} SeqDesc;

static int format_is_float32(const char *fmt, int itemsize, int *is_f32) {
    if (fmt == NULL) {
        return 0;
    }
    while (*fmt == '@' || *fmt == '<' || *fmt == '>' || *fmt == '=' ||
           *fmt == '!') {
        ++fmt;
    }
    if (*fmt == 'f' && itemsize == 4) {
        *is_f32 = 1;
        return 1;
    }
    if (*fmt == 'd' && itemsize == 8) {
        *is_f32 = 0;
        return 1;
    }
    return 0;
}

static int parse_seq(PyObject *obj, int channels, SeqDesc *seq) {
    memset(seq, 0, sizeof(*seq));
    if (PyObject_GetBuffer(obj, &seq->buf, PyBUF_FORMAT) != 0) {
        return -1; /* TypeError already set by the buffer protocol */
    }
    if (!format_is_float32(seq->buf.format, seq->buf.itemsize,
                           &seq->is_f32)) {
        const char *fmt = seq->buf.format ? seq->buf.format : "(none)";
        PyErr_Format(PyExc_TypeError,
                     "mc_dtw: sequence buffers must be float32 ('f') or "
                     "float64 ('d'); got format '%s' itemsize=%zd",
                     fmt, (Py_ssize_t)seq->buf.itemsize);
        PyBuffer_Release(&seq->buf);
        return -1;
    }
    Py_ssize_t itemsize = seq->buf.itemsize;
    if (seq->buf.ndim == 2) {
        if (seq->buf.shape[1] != (Py_ssize_t)channels) {
            PyErr_SetString(PyExc_ValueError,
                            "mc_dtw: all sequences must share the same "
                            "channel count");
            PyBuffer_Release(&seq->buf);
            return -1;
        }
        if (seq->buf.strides == NULL ||
            seq->buf.strides[1] != itemsize ||
            seq->buf.strides[0] != (Py_ssize_t)channels * itemsize) {
            PyErr_SetString(PyExc_ValueError,
                            "mc_dtw: 2-D sequence buffers must be "
                            "C-contiguous with shape (length, channels)");
            PyBuffer_Release(&seq->buf);
            return -1;
        }
        seq->n = (int)seq->buf.shape[0];
    } else if (seq->buf.ndim == 1) {
        Py_ssize_t frame_bytes = (Py_ssize_t)channels * itemsize;
        if (seq->buf.len % frame_bytes != 0) {
            PyErr_SetString(PyExc_ValueError,
                            "mc_dtw: flattened sequence length is not a "
                            "multiple of channels * itemsize");
            PyBuffer_Release(&seq->buf);
            return -1;
        }
        if (seq->buf.strides == NULL || seq->buf.strides[0] != itemsize) {
            PyErr_SetString(PyExc_ValueError,
                            "mc_dtw: flattened sequence buffers must be "
                            "C-contiguous");
            PyBuffer_Release(&seq->buf);
            return -1;
        }
        seq->n = (int)(seq->buf.len / frame_bytes);
    } else {
        PyErr_SetString(PyExc_ValueError,
                        "mc_dtw: sequence buffers must be 1-D flattened or "
                        "2-D (length, channels)");
        PyBuffer_Release(&seq->buf);
        return -1;
    }
    if (seq->n <= 0) {
        PyErr_SetString(PyExc_ValueError,
                        "mc_dtw: zero-length sequences are not supported");
        PyBuffer_Release(&seq->buf);
        return -1;
    }
    seq->ptr = seq->buf.buf;
    return 0;
}

static PyObject *kernel_error(int rc, const char *context) {
    const char *message = mcdtw_strerror(rc);
    switch (rc) {
    case MC_DTW_OK:
        Py_RETURN_NONE;
    case MC_DTW_ERR_ZERO_LENGTH:
    case MC_DTW_ERR_WINDOW_UNREACHABLE:
    case MC_DTW_ERR_CHANNELS:
    case MC_DTW_ERR_INVALID_ARG:
        PyErr_Format(PyExc_ValueError, "mc_dtw: %s: %s", context, message);
        return NULL;
    case MC_DTW_ERR_NOMEM:
        return PyErr_NoMemory();
    default:
        PyErr_Format(PyExc_RuntimeError, "mc_dtw: %s: %s", context, message);
        return NULL;
    }
}

static int invoke_kernel(const SeqDesc *x, const SeqDesc *y, int channels,
                         int window, double cutoff, int want_path,
                         int *path_i, int *path_j, int path_cap,
                         int *path_len, int *truncated, double *cost) {
    if (x->is_f32 != y->is_f32) {
        PyErr_SetString(PyExc_TypeError,
                        "mc_dtw: pair sequences must use the same float "
                        "dtype (float32/float64)");
        return -1;
    }
    if (x->is_f32) {
        return mcdtw_pair_f32((const float *)x->ptr, (const float *)y->ptr,
                              x->n, y->n, channels, window, cutoff,
                              want_path, path_i, path_j, path_cap,
                              path_len, truncated, cost);
    }
    return mcdtw_pair_f64((const double *)x->ptr, (const double *)y->ptr,
                           x->n, y->n, channels, window, cutoff,
                           want_path, path_i, path_j, path_cap, path_len,
                           truncated, cost);
}

/* ---------------- single pair ---------------- */

static PyObject *native_pair(PyObject *self, PyObject *args,
                             PyObject *kwds) {
    (void)self;
    static char *keywords[] = {"a", "b", "window", "cutoff", "want_path",
                               "channels", NULL};
    PyObject *a_obj = NULL, *b_obj = NULL;
    long window = -1;
    double cutoff = INFINITY;
    int want_path = 1;
    long channels = 0;

    if (!PyArg_ParseTupleAndKeywords(args, kwds, "OOldil", keywords,
                                    &a_obj, &b_obj, &window, &cutoff,
                                    &want_path, &channels)) {
        return NULL;
    }
    if (channels <= 0) {
        PyErr_SetString(PyExc_ValueError, "mc_dtw: channels must be >= 1");
        return NULL;
    }
    if (window < 0) {
        PyErr_SetString(PyExc_ValueError,
                        "mc_dtw: window must be a non-negative integer");
        return NULL;
    }

    SeqDesc a, b;
    if (parse_seq(a_obj, (int)channels, &a) != 0) {
        return NULL;
    }
    if (parse_seq(b_obj, (int)channels, &b) != 0) {
        PyBuffer_Release(&a.buf);
        return NULL;
    }

    int path_cap = a.n + b.n + 4;
    int *path_i = (int *)malloc((size_t)path_cap * sizeof(int));
    int *path_j = (int *)malloc((size_t)path_cap * sizeof(int));
    if (path_i == NULL || path_j == NULL) {
        free(path_i);
        free(path_j);
        PyBuffer_Release(&a.buf);
        PyBuffer_Release(&b.buf);
        return PyErr_NoMemory();
    }

    int path_len = 0, truncated = 0;
    double cost = 0.0;
    int rc = invoke_kernel(&a, &b, (int)channels, (int)window, cutoff,
                           want_path ? 1 : 0, path_i, path_j, path_cap,
                           &path_len, &truncated, &cost);
    if (rc != MC_DTW_OK) {
        free(path_i);
        free(path_j);
        PyBuffer_Release(&a.buf);
        PyBuffer_Release(&b.buf);
        if (rc == -1) {
            return NULL; /* TypeError already set by invoke_kernel */
        }
        return kernel_error(rc, "dtw_pair");
    }

    PyObject *path_obj = Py_None;
    if (want_path && path_len > 0) {
        path_obj = PyTuple_New((Py_ssize_t)path_len);
        if (path_obj == NULL) {
            free(path_i);
            free(path_j);
            PyBuffer_Release(&a.buf);
            PyBuffer_Release(&b.buf);
            return NULL;
        }
        for (int k = 0; k < path_len; ++k) {
            PyObject *point = PyTuple_Pack(2, PyLong_FromLong(path_i[k]),
                                           PyLong_FromLong(path_j[k]));
            if (point == NULL) {
                Py_DECREF(path_obj);
                free(path_i);
                free(path_j);
                PyBuffer_Release(&a.buf);
                PyBuffer_Release(&b.buf);
                return NULL;
            }
            PyTuple_SET_ITEM(path_obj, k, point);
        }
    }

    free(path_i);
    free(path_j);
    PyBuffer_Release(&a.buf);
    PyBuffer_Release(&b.buf);

    PyObject *result = PyTuple_New(3);
    if (result == NULL) {
        if (path_obj != Py_None) Py_DECREF(path_obj);
        return NULL;
    }
    PyTuple_SET_ITEM(result, 0, PyFloat_FromDouble(cost));
    PyTuple_SET_ITEM(result, 1, PyBool_FromLong(truncated));
    if (path_obj == Py_None) {
        Py_INCREF(Py_None);
    }
    PyTuple_SET_ITEM(result, 2, path_obj);
    return result;
}

/* ---------------- batch ---------------- */

typedef struct {
    const SeqDesc *seqs;
    int nseq;
    int channels;
    int window;
    double cutoff;
    double *costs;
    int *trunc;
    int tid;
    int nthreads;
    int error_rc;
} BatchWorker;

static void *batch_worker_main(void *arg) {
    BatchWorker *wk = (BatchWorker *)arg;
    wk->error_rc = MC_DTW_OK;
    for (int i = wk->tid; i < wk->nseq; i += wk->nthreads) {
        for (int j = i; j < wk->nseq; ++j) {
            int path_len = 0, truncated = 0;
            double cost = 0.0;
            int rc = invoke_kernel(&wk->seqs[i], &wk->seqs[j],
                                   wk->channels, wk->window, wk->cutoff, 0,
                                   NULL, NULL, 0, &path_len, &truncated,
                                   &cost);
            if (rc != MC_DTW_OK) {
                wk->error_rc = rc;
                return NULL;
            }
            wk->costs[(size_t)i * wk->nseq + j] = cost;
            wk->costs[(size_t)j * wk->nseq + i] = cost;
            wk->trunc[(size_t)i * wk->nseq + j] = truncated;
            wk->trunc[(size_t)j * wk->nseq + i] = truncated;
        }
    }
    return NULL;
}

static PyObject *native_batch(PyObject *self, PyObject *args,
                             PyObject *kwds) {
    (void)self;
    static char *keywords[] = {"sequences", "window", "cutoff",
                               "want_paths", "threads", "channels", NULL};
    PyObject *seq_obj = NULL;
    long window = -1;
    double cutoff = INFINITY;
    int want_paths = 0;
    long threads = 1;
    long channels = 0;

    if (!PyArg_ParseTupleAndKeywords(args, kwds, "Oldill", keywords,
                                    &seq_obj, &window, &cutoff,
                                    &want_paths, &threads, &channels)) {
        return NULL;
    }
    if (channels <= 0 || window < 0 || threads < 1) {
        PyErr_SetString(PyExc_ValueError,
                        "mc_dtw: invalid batch parameters");
        return NULL;
    }
    PyObject *fast = PySequence_Fast(seq_obj,
                                    "sequences must be a sequence of "
                                    "buffer-protocol arrays");
    if (fast == NULL) {
        return NULL;
    }
    int nseq = (int)PySequence_Fast_GET_SIZE(fast);
    if (nseq == 0) {
        Py_DECREF(fast);
        PyErr_SetString(PyExc_ValueError,
                        "mc_dtw: batch must contain at least one sequence");
        return NULL;
    }

    SeqDesc *seqs = (SeqDesc *)calloc((size_t)nseq, sizeof(SeqDesc));
    if (seqs == NULL) {
        Py_DECREF(fast);
        return PyErr_NoMemory();
    }
    for (int i = 0; i < nseq; ++i) {
        PyObject *item = PySequence_Fast_GET_ITEM(fast, i);
        if (parse_seq(item, (int)channels, &seqs[i]) != 0) {
            for (int k = 0; k < i; ++k) PyBuffer_Release(&seqs[k].buf);
            free(seqs);
            Py_DECREF(fast);
            return NULL;
        }
        if (i > 0 && seqs[i].is_f32 != seqs[0].is_f32) {
            for (int k = 0; k <= i; ++k) PyBuffer_Release(&seqs[k].buf);
            free(seqs);
            Py_DECREF(fast);
            PyErr_SetString(PyExc_TypeError,
                            "mc_dtw: batch sequences must share one float "
                            "dtype");
            return NULL;
        }
    }
    Py_DECREF(fast);

    Py_ssize_t matrix = (Py_ssize_t)nseq * nseq;
    double *costs = (double *)malloc((size_t)matrix * sizeof(double));
    int *trunc = (int *)calloc((size_t)matrix, sizeof(int));
    if (costs == NULL || trunc == NULL) {
        free(costs);
        free(trunc);
        for (int i = 0; i < nseq; ++i) PyBuffer_Release(&seqs[i].buf);
        free(seqs);
        return PyErr_NoMemory();
    }

    PyObject *paths_list = NULL;
    int kernel_rc = MC_DTW_OK;

    if (want_paths) {
        /* Path mode: sequential ordered pairs, small batches. */
        paths_list = PyList_New((Py_ssize_t)matrix);
        if (paths_list == NULL) {
            kernel_rc = MC_DTW_ERR_NOMEM;
            goto batch_cleanup;
        }
        for (Py_ssize_t idx = 0; idx < matrix; ++idx) {
            PyList_SET_ITEM(paths_list, idx, Py_None);
            Py_INCREF(Py_None);
        }
        for (int i = 0; i < nseq && kernel_rc == MC_DTW_OK; ++i) {
            for (int j = 0; j < nseq; ++j) {
                int cap = seqs[i].n + seqs[j].n + 4;
                int *pi = (int *)malloc((size_t)cap * sizeof(int));
                int *pj = (int *)malloc((size_t)cap * sizeof(int));
                if (pi == NULL || pj == NULL) {
                    free(pi);
                    free(pj);
                    kernel_rc = MC_DTW_ERR_NOMEM;
                    break;
                }
                int plen = 0, tr = 0;
                double cost = 0.0;
                kernel_rc = invoke_kernel(&seqs[i], &seqs[j],
                                          (int)channels, (int)window, cutoff,
                                          1, pi, pj, cap, &plen, &tr, &cost);
                costs[(size_t)i * nseq + j] = cost;
                trunc[(size_t)i * nseq + j] = tr;
                if (plen > 0) {
                    PyObject *path = PyTuple_New((Py_ssize_t)plen);
                    if (path == NULL) {
                        free(pi);
                        free(pj);
                        kernel_rc = MC_DTW_ERR_NOMEM;
                        break;
                    }
                    for (int k = 0; k < plen; ++k) {
                        PyObject *point = PyTuple_Pack(
                            2, PyLong_FromLong(pi[k]), PyLong_FromLong(pj[k]));
                        if (point == NULL) {
                            Py_DECREF(path);
                            path = NULL;
                            free(pi);
                            free(pj);
                            kernel_rc = MC_DTW_ERR_NOMEM;
                            break;
                        }
                        PyTuple_SET_ITEM(path, k, point);
                    }
                    if (path != NULL) {
                        Py_ssize_t slot = (Py_ssize_t)i * nseq + j;
                        Py_DECREF(PyList_GET_ITEM(paths_list, slot));
                        PyList_SET_ITEM(paths_list, slot, path);
                    }
                }
                free(pi);
                free(pj);
                if (kernel_rc != MC_DTW_OK) break;
            }
        }
    } else {
        int nthreads = (int)threads;
        if (nthreads > nseq) nthreads = nseq;
        if (nthreads > 1) {
            BatchWorker *workers =
                (BatchWorker *)calloc((size_t)nthreads, sizeof(BatchWorker));
            pthread_t *thread_ids =
                (pthread_t *)malloc((size_t)nthreads * sizeof(pthread_t));
            if (workers == NULL || thread_ids == NULL) {
                free(workers);
                free(thread_ids);
                kernel_rc = MC_DTW_ERR_NOMEM;
                goto batch_cleanup;
            }
            for (int t = 0; t < nthreads; ++t) {
                workers[t].seqs = seqs;
                workers[t].nseq = nseq;
                workers[t].channels = (int)channels;
                workers[t].window = (int)window;
                workers[t].cutoff = cutoff;
                workers[t].costs = costs;
                workers[t].trunc = trunc;
                workers[t].tid = t;
                workers[t].nthreads = nthreads;
                workers[t].error_rc = MC_DTW_OK;
            }
            int *created = (int *)calloc((size_t)nthreads, sizeof(int));
            Py_BEGIN_ALLOW_THREADS
            for (int t = 1; t < nthreads; ++t) {
                if (pthread_create(&thread_ids[t], NULL, batch_worker_main,
                                   &workers[t]) == 0) {
                    created[t] = 1;
                }
            }
            batch_worker_main(&workers[0]);
            for (int t = 1; t < nthreads; ++t) {
                if (created[t]) {
                    pthread_join(thread_ids[t], NULL);
                } else {
                    batch_worker_main(&workers[t]);
                }
            }
            Py_END_ALLOW_THREADS
            free(created);
            for (int t = 0; t < nthreads; ++t) {
                if (workers[t].error_rc != MC_DTW_OK) {
                    kernel_rc = workers[t].error_rc;
                    break;
                }
            }
            free(workers);
            free(thread_ids);
        } else {
            BatchWorker one;
            memset(&one, 0, sizeof(one));
            one.seqs = seqs;
            one.nseq = nseq;
            one.channels = (int)channels;
            one.window = (int)window;
            one.cutoff = cutoff;
            one.costs = costs;
            one.trunc = trunc;
            one.tid = 0;
            one.nthreads = 1;
            batch_worker_main(&one);
            kernel_rc = one.error_rc;
        }
    }

batch_cleanup:
    for (int i = 0; i < nseq; ++i) PyBuffer_Release(&seqs[i].buf);
    free(seqs);

    if (kernel_rc != MC_DTW_OK) {
        free(costs);
        free(trunc);
        Py_XDECREF(paths_list);
        return kernel_error(kernel_rc, "batch_dtw");
    }

    PyObject *cost_list = PyList_New(matrix);
    PyObject *trunc_list = PyList_New(matrix);
    if (cost_list == NULL || trunc_list == NULL) {
        Py_XDECREF(cost_list);
        Py_XDECREF(trunc_list);
        Py_XDECREF(paths_list);
        free(costs);
        free(trunc);
        return NULL;
    }
    for (Py_ssize_t k = 0; k < matrix; ++k) {
        PyList_SET_ITEM(cost_list, k, PyFloat_FromDouble(costs[k]));
        PyList_SET_ITEM(trunc_list, k, PyBool_FromLong(trunc[k]));
    }
    free(costs);
    free(trunc);

    PyObject *result = PyTuple_New(3);
    if (result == NULL) {
        Py_DECREF(cost_list);
        Py_DECREF(trunc_list);
        Py_XDECREF(paths_list);
        return NULL;
    }
    PyTuple_SET_ITEM(result, 0, cost_list);
    PyTuple_SET_ITEM(result, 1, trunc_list);
    PyTuple_SET_ITEM(result, 2, paths_list != NULL ? paths_list : Py_None);
    if (paths_list == NULL) {
        Py_INCREF(Py_None);
    }
    return result;
}

static PyMethodDef mc_dtw_native_methods[] = {
    {"pair", (PyCFunction)native_pair, METH_VARARGS | METH_KEYWORDS,
     "Compute one banded multichannel DTW pair via the C kernel."},
    {"batch", (PyCFunction)native_batch, METH_VARARGS | METH_KEYWORDS,
     "Compute all (or ordered) pairs of a batch via the C kernel."},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef mc_dtw_native_module = {
    PyModuleDef_HEAD_INIT,
    "_native",
    "Native C kernel for multichannel banded DTW with early-abandon.",
    -1,
    mc_dtw_native_methods,
    NULL,
    NULL,
    NULL,
    NULL
};

PyMODINIT_FUNC PyInit__native(void) {
    return PyModule_Create(&mc_dtw_native_module);
}
