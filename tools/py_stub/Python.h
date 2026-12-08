/*
 * Minimal CPython C API declaration stub for OFFLINE syntax/type checking
 * of native/_mc_dtw_native.c when no Python development headers are
 * available in the agent sandbox. It is never used by the real build
 * (setup.py / python-config provide the genuine Python.h).
 *
 * Usage: clang -fsyntax-only -I tools/py_stub -I native \
 *          native/_mc_dtw_native.c
 */
#ifndef PY_STUB_PYTHON_H
#define PY_STUB_PYTHON_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef long Py_ssize_t;
#ifndef PY_SSIZE_T_CLEAN
#define PY_SSIZE_T_CLEAN 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PyObject PyObject;
typedef struct PyTypeObject PyTypeObject;
typedef struct PyThreadState PyThreadState;

typedef struct {
    void *buf;
    Py_ssize_t len;
    Py_ssize_t itemsize;
    char *format;
    int ndim;
    Py_ssize_t *shape;
    Py_ssize_t *strides;
    Py_ssize_t *suboffsets;
    void *internal;
} Py_buffer;

#define PyBUF_FORMAT 0x0004

typedef PyObject *(*PyCFunction)(PyObject *, PyObject *);
typedef PyObject *(*PyCFunctionWithKeywords)(PyObject *, PyObject *,
                                             PyObject *);

#define METH_VARARGS 0x0001
#define METH_KEYWORDS 0x0002

typedef struct PyMethodDef {
    const char *ml_name;
    PyCFunction ml_meth;
    int ml_flags;
    const char *ml_doc;
} PyMethodDef;

typedef struct PyModuleDef {
    int m_base;
    const char *m_name;
    const char *m_doc;
    Py_ssize_t m_size;
    PyMethodDef *m_methods;
    void *m_slots;
    void *m_traverse;
    void *m_clear;
    void *m_free;
} PyModuleDef;

#define PyModuleDef_HEAD_INIT 0
#define PyMODINIT_FUNC PyObject *

extern PyObject _Py_NoneStruct;
#define Py_None (&_Py_NoneStruct)

extern PyObject *_PyExc_ValueError;
extern PyObject *_PyExc_TypeError;
extern PyObject *_PyExc_RuntimeError;
#define PyExc_ValueError _PyExc_ValueError
#define PyExc_TypeError _PyExc_TypeError
#define PyExc_RuntimeError _PyExc_RuntimeError

void Py_INCREF(PyObject *);
void Py_DECREF(PyObject *);
#define Py_XINCREF(o) do { if ((o) != NULL) Py_INCREF((o)); } while (0)
#define Py_XDECREF(o) do { if ((o) != NULL) Py_DECREF((o)); } while (0)

PyObject *PyModule_Create(PyModuleDef *);
int PyArg_ParseTupleAndKeywords(PyObject *, PyObject *, const char *,
                                char **, ...);

PyObject *PySequence_Fast(PyObject *, const char *);
Py_ssize_t PySequence_Fast_GET_SIZE(PyObject *);
PyObject *PySequence_Fast_GET_ITEM(PyObject *, Py_ssize_t);

PyObject *PyList_New(Py_ssize_t);
PyObject *PyList_GET_ITEM(PyObject *, Py_ssize_t);
void PyList_SET_ITEM(PyObject *, Py_ssize_t, PyObject *);

PyObject *PyTuple_New(Py_ssize_t);
void PyTuple_SET_ITEM(PyObject *, Py_ssize_t, PyObject *);
PyObject *PyTuple_Pack(Py_ssize_t, ...);

PyObject *PyFloat_FromDouble(double);
PyObject *PyBool_FromLong(long);
PyObject *PyLong_FromLong(long);

int PyObject_GetBuffer(PyObject *, Py_buffer *, int);
void PyBuffer_Release(Py_buffer *);

PyObject *PyErr_Format(PyObject *, const char *, ...);
PyObject *PyErr_NoMemory(void);
void PyErr_SetString(PyObject *, const char *);

#define Py_RETURN_NONE \
    do { Py_INCREF(Py_None); return Py_None; } while (0)

PyThreadState *PyEval_SaveThread(void);
void PyEval_RestoreThread(PyThreadState *);

/* Mimic the real CPython bare-block macros so call sites without a
 * trailing semicolon parse exactly as they do against Python.h. */
#define Py_BEGIN_ALLOW_THREADS \
    { PyThreadState *_save = PyEval_SaveThread();
#define Py_END_ALLOW_THREADS \
        PyEval_RestoreThread(_save); }

#ifdef __cplusplus
}
#endif

#endif /* PY_STUB_PYTHON_H */
