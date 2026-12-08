#define PY_SSIZE_T_CLEAN

#include <Python.h>

#include <stdint.h>
#include <stdlib.h>

#include "rdp_core.h"

static int rdp_buffer_to_array(Py_buffer *buffer, rdp_array *array) {
    if (buffer->ndim != 1 || buffer->shape == NULL) {
        PyErr_SetString(PyExc_ValueError,
                        "timestamps and values must be one-dimensional sequences");
        return -1;
    }

    rdp_dtype dtype = rdp_dtype_from_format(buffer->format,
                                             (size_t)buffer->itemsize);
    if (dtype == RDP_DT_UNKNOWN) {
        PyErr_Format(PyExc_TypeError,
                     "unsupported numeric buffer dtype format '%s'",
                     buffer->format != NULL ? buffer->format : "?");
        return -1;
    }

    Py_ssize_t stride = buffer->strides != NULL
                            ? buffer->strides[0]
                            : buffer->itemsize;

    array->data = (const unsigned char *)buffer->buf;
    array->stride = (ptrdiff_t)stride;
    array->length = (size_t)buffer->shape[0];
    array->dtype = dtype;
    return 0;
}

static PyObject *rdp_native_decimate_raw(PyObject *self,
                                        PyObject *args,
                                        PyObject *kwargs) {
    (void)self;
    static char *keywords[] = {"timestamps", "values", "tolerance", NULL};
    PyObject *timestamp_object = NULL;
    PyObject *value_object = NULL;
    double tolerance = 0.0;

    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "OOd:decimate_raw",
                                     keywords, &timestamp_object,
                                     &value_object, &tolerance)) {
        return NULL;
    }

    Py_buffer timestamp_buffer;
    Py_buffer value_buffer;

    if (PyObject_GetBuffer(timestamp_object, &timestamp_buffer,
                           PyBUF_FORMAT | PyBUF_STRIDES) != 0) {
        return NULL;
    }
    if (PyObject_GetBuffer(value_object, &value_buffer,
                           PyBUF_FORMAT | PyBUF_STRIDES) != 0) {
        PyBuffer_Release(&timestamp_buffer);
        return NULL;
    }

    rdp_array timestamps;
    rdp_array values;
    if (rdp_buffer_to_array(&timestamp_buffer, &timestamps) != 0 ||
        rdp_buffer_to_array(&value_buffer, &values) != 0) {
        PyBuffer_Release(&value_buffer);
        PyBuffer_Release(&timestamp_buffer);
        return NULL;
    }

    uint64_t *keep = NULL;
    size_t word_count = 0;
    rdp_status status = rdp_mark_keep(&timestamps, &values, tolerance,
                                       &keep, &word_count);

    PyBuffer_Release(&value_buffer);
    PyBuffer_Release(&timestamp_buffer);

    if (status == RDP_E_ARGUMENT) {
        PyErr_SetString(PyExc_ValueError,
                        "inputs must be equal-length 1D sequences and "
                        "tolerance must be non-negative");
        return NULL;
    }
    if (status == RDP_E_DTYPE) {
        PyErr_SetString(PyExc_TypeError, "unsupported numeric dtype");
        return NULL;
    }
    if (status != RDP_OK) {
        PyErr_SetString(PyExc_MemoryError, "failed to allocate decimation state");
        return NULL;
    }

    size_t count = rdp_keep_count(keep, word_count);
    Py_ssize_t byte_count = (Py_ssize_t)(count * sizeof(int64_t));
    PyObject *raw_indices = PyByteArray_FromStringAndSize(NULL, byte_count);
    if (raw_indices == NULL) {
        free(keep);
        return NULL;
    }

    if (count != 0) {
        int64_t *output = (int64_t *)PyByteArray_AsString(raw_indices);
        if (output == NULL) {
            Py_DECREF(raw_indices);
            free(keep);
            return NULL;
        }
        rdp_keep_collect(keep, timestamps.length, output);
    }

    free(keep);
    return raw_indices;
}

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wcast-function-type-mismatch"
#endif

static PyMethodDef rdp_native_methods[] = {
    {"decimate_raw", (PyCFunction)rdp_native_decimate_raw,
     METH_VARARGS | METH_KEYWORDS,
     "Return packed native int64 indices as a bytearray."},
    {NULL, NULL, 0, NULL}
};

#if defined(__clang__)
#pragma clang diagnostic pop
#endif

static struct PyModuleDef rdp_native_module = {
    PyModuleDef_HEAD_INIT,
    "_native",
    "Native perpendicular-distance polyline decimation core.",
    -1,
    rdp_native_methods,
    NULL,
    NULL,
    NULL,
    NULL
};

PyMODINIT_FUNC PyInit__native(void) {
    return PyModule_Create(&rdp_native_module);
}
