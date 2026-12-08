#define PY_SSIZE_T_CLEAN
#include <Python.h>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

#include "saca_core.hpp"

namespace {

struct TokenSuffixArray {
    PyObject_HEAD
    std::uint32_t* sa;
    std::uint32_t* lcp;
    std::uint32_t* owned_tokens;
    Py_buffer view;
    const unsigned char* data;
    Py_ssize_t stride;
    std::uint32_t n;
    int has_view;
    int token_signed;
    int domain_signed;
    int swap_bytes;
};

struct Pattern {
    std::uint32_t* data;
    std::size_t size;
};

static int host_is_little_endian() {
    const std::uint16_t value = 1;
    return *reinterpret_cast<const unsigned char*>(&value);
}

static std::uint32_t swap_u32(std::uint32_t value) {
    return ((value & 0x000000ffu) << 24)
        | ((value & 0x0000ff00u) << 8)
        | ((value & 0x00ff0000u) >> 8)
        | ((value & 0xff000000u) >> 24);
}

static int parse_integer_format(
    const Py_buffer& view,
    int* is_signed,
    int* needs_swap) {
    if (view.itemsize != 4) {
        PyErr_Format(
            PyExc_TypeError,
            "TokenID buffer must have 4-byte integer items, got itemsize %zd",
            view.itemsize);
        return -1;
    }
    if (view.format == nullptr) {
        PyErr_SetString(
            PyExc_TypeError,
            "TokenID buffer must expose a signed or unsigned 32-bit integer format");
        return -1;
    }

    const char* format = view.format;
    int little = host_is_little_endian();
    int swap = 0;
    if (*format == '@' || *format == '=' || *format == '^') {
        ++format;
    } else if (*format == '<') {
        swap = !little;
        ++format;
    } else if (*format == '>' || *format == '!') {
        swap = little;
        ++format;
    }

    const char code = *format++;
    switch (code) {
        case 'i':
        case 'l':
            *is_signed = 1;
            break;
        case 'I':
        case 'L':
            *is_signed = 0;
            break;
        default:
            PyErr_Format(
                PyExc_TypeError,
                "TokenID buffer must contain signed/unsigned 32-bit integers, got format '%s'",
                view.format);
            return -1;
    }

    if (*format != '\0') {
        while (*format >= '0' && *format <= '9') ++format;
        if (*format != '\0') {
            PyErr_Format(
                PyExc_TypeError,
                "Unsupported TokenID buffer format '%s'",
                view.format);
            return -1;
        }
    }

    *needs_swap = swap;
    return 0;
}

static inline std::uint32_t token_at(
    const TokenSuffixArray* self,
    std::uint32_t position) {
    std::uint32_t value;
    const unsigned char* address =
        self->data + static_cast<Py_ssize_t>(position) * self->stride;
    std::memcpy(&value, address, sizeof(value));
    if (self->swap_bytes) value = swap_u32(value);
    if (self->token_signed) value ^= 0x80000000u;
    return value;
}

static int token_from_python(
    PyObject* object,
    int domain_signed,
    std::uint32_t* output) {
    PyObject* index = PyNumber_Index(object);
    if (index == nullptr) {
        PyErr_Clear();
        PyErr_SetString(PyExc_TypeError, "TokenID values must be integers");
        return -1;
    }
    const long long value = PyLong_AsLongLong(index);
    Py_DECREF(index);
    if (value == -1 && PyErr_Occurred()) {
        PyErr_Clear();
        PyErr_SetString(
            PyExc_OverflowError,
            "TokenID value is outside the supported 32-bit integer range");
        return -1;
    }

    if (domain_signed) {
        if (value < static_cast<long long>(INT32_MIN)
            || value > static_cast<long long>(INT32_MAX)) {
            PyErr_SetString(
                PyExc_OverflowError,
                "TokenID value is outside the signed 32-bit range");
            return -1;
        }
        *output = static_cast<std::uint32_t>(static_cast<std::int32_t>(value))
            ^ 0x80000000u;
    } else {
        if (value < 0 || value > static_cast<long long>(UINT32_MAX)) {
            PyErr_SetString(
                PyExc_OverflowError,
                "TokenID value is outside the unsigned 32-bit range");
            return -1;
        }
        *output = static_cast<std::uint32_t>(value);
    }
    return 0;
}

static int prepare_sequence(
    PyObject* object,
    TokenSuffixArray* self) {
    PyObject* fast = PySequence_Fast(
        object, "TokenID sequence must be an iterable of integers");
    if (fast == nullptr) return -1;

    const Py_ssize_t length = PySequence_Fast_GET_SIZE(fast);
    if (length > static_cast<Py_ssize_t>(UINT32_MAX)) {
        Py_DECREF(fast);
        PyErr_SetString(PyExc_OverflowError, "TokenID sequence is too long");
        return -1;
    }

    std::uint32_t* values = nullptr;
    if (length != 0) {
        if (static_cast<std::size_t>(length)
            > std::numeric_limits<std::size_t>::max() / sizeof(std::uint32_t)) {
            Py_DECREF(fast);
            PyErr_NoMemory();
            return -1;
        }
        values = static_cast<std::uint32_t*>(
            PyMem_Malloc(static_cast<std::size_t>(length) * sizeof(std::uint32_t)));
        if (values == nullptr) {
            Py_DECREF(fast);
            PyErr_NoMemory();
            return -1;
        }
    }

    long long minimum = 0;
    long long maximum = 0;
    PyObject** items = PySequence_Fast_ITEMS(fast);
    for (Py_ssize_t i = 0; i < length; ++i) {
        PyObject* index = PyNumber_Index(items[i]);
        if (index == nullptr) {
            PyErr_Clear();
            PyErr_SetString(PyExc_TypeError, "TokenID values must be integers");
            PyMem_Free(values);
            Py_DECREF(fast);
            return -1;
        }
        const long long value = PyLong_AsLongLong(index);
        Py_DECREF(index);
        if (value == -1 && PyErr_Occurred()) {
            PyErr_Clear();
            PyErr_SetString(
                PyExc_OverflowError,
                "TokenID value is outside the supported 32-bit integer range");
            PyMem_Free(values);
            Py_DECREF(fast);
            return -1;
        }
        if (value < static_cast<long long>(INT32_MIN)
            || value > static_cast<long long>(UINT32_MAX)) {
            PyErr_SetString(
                PyExc_OverflowError,
                "TokenID value is outside the supported 32-bit integer range");
            PyMem_Free(values);
            Py_DECREF(fast);
            return -1;
        }
        values[i] = static_cast<std::uint32_t>(value);
        if (i == 0) {
            minimum = maximum = value;
        } else {
            if (value < minimum) minimum = value;
            if (value > maximum) maximum = value;
        }
    }
    Py_DECREF(fast);

    const int has_negative = minimum < 0;
    if (has_negative && maximum > static_cast<long long>(INT32_MAX)) {
        PyErr_SetString(
            PyExc_OverflowError,
            "A signed TokenID sequence cannot mix negative values with values above INT32_MAX");
        PyMem_Free(values);
        return -1;
    }

    self->token_signed = has_negative;
    self->domain_signed = has_negative;
    if (has_negative) {
        for (Py_ssize_t i = 0; i < length; ++i) {
            values[i] ^= 0x80000000u;
        }
    }

    self->owned_tokens = values;
    self->data = reinterpret_cast<const unsigned char*>(values);
    self->stride = static_cast<Py_ssize_t>(sizeof(std::uint32_t));
    self->n = static_cast<std::uint32_t>(length);
    return 0;
}

static int prepare_buffer(
    PyObject* object,
    TokenSuffixArray* self) {
    if (PyObject_GetBuffer(
            object,
            &self->view,
            PyBUF_FORMAT | PyBUF_ND | PyBUF_STRIDES) < 0) {
        return -1;
    }
    self->has_view = 1;

    if (self->view.ndim != 1) {
        PyErr_Format(
            PyExc_TypeError,
            "TokenID buffer must be one-dimensional, got ndim=%d",
            self->view.ndim);
        return -1;
    }

    int is_signed = 0;
    int needs_swap = 0;
    if (parse_integer_format(self->view, &is_signed, &needs_swap) < 0) {
        return -1;
    }

    const Py_ssize_t length = self->view.shape == nullptr
        ? self->view.len / self->view.itemsize
        : self->view.shape[0];
    if (length < 0 || length > static_cast<Py_ssize_t>(UINT32_MAX)) {
        PyErr_SetString(PyExc_OverflowError, "TokenID buffer is too long");
        return -1;
    }

    const Py_ssize_t stride = self->view.strides == nullptr
        ? self->view.itemsize
        : self->view.strides[0];
    if (length != 0) {
        const long double maximum_address =
            static_cast<long double>(length - 1)
            * static_cast<long double>(stride < 0 ? -stride : stride);
        if (maximum_address > static_cast<long double>(PTRDIFF_MAX)) {
            PyErr_SetString(PyExc_OverflowError, "TokenID buffer stride is too large");
            return -1;
        }
    }

    self->data = static_cast<const unsigned char*>(self->view.buf);
    self->stride = stride;
    self->n = static_cast<std::uint32_t>(length);
    self->token_signed = is_signed;
    self->domain_signed = is_signed;
    self->swap_bytes = needs_swap;
    return 0;
}

static int prepare_input(
    PyObject* object,
    TokenSuffixArray* self) {
    if (PyObject_CheckBuffer(object)) {
        return prepare_buffer(object, self);
    }
    return prepare_sequence(object, self);
}

static int allocate_and_build(TokenSuffixArray* self) {
    const std::size_t n = self->n;
    if (n == 0) return 0;
    if (n > std::numeric_limits<std::size_t>::max() / sizeof(std::uint32_t)) {
        PyErr_NoMemory();
        return -1;
    }

    self->sa = static_cast<std::uint32_t*>(
        PyMem_Malloc(n * sizeof(std::uint32_t)));
    std::uint32_t* work_a = static_cast<std::uint32_t*>(
        PyMem_Malloc(n * sizeof(std::uint32_t)));
    std::uint32_t* work_b = static_cast<std::uint32_t*>(
        PyMem_Malloc(n * sizeof(std::uint32_t)));
    if (self->sa == nullptr || work_a == nullptr || work_b == nullptr) {
        PyMem_Free(self->sa);
        PyMem_Free(work_a);
        PyMem_Free(work_b);
        self->sa = nullptr;
        PyErr_NoMemory();
        return -1;
    }

    const auto get = [self](std::uint32_t position) {
        return token_at(self, position);
    };
    const token_suffix_array::BuildResult result =
        token_suffix_array::build_suffix_array(
            n, get, self->sa, work_a, work_b);

    if (result.lcp_ready) {
        self->lcp = result.lcp_buffer;
        if (result.lcp_buffer == work_a) {
            PyMem_Free(work_b);
        } else {
            PyMem_Free(work_a);
        }
        return 0;
    }

    token_suffix_array::compute_lcp(
        n, get, self->sa, result.rank, result.lcp_buffer);
    self->lcp = result.lcp_buffer;
    if (result.rank == work_a) {
        PyMem_Free(work_a);
    } else if (result.rank == work_b) {
        PyMem_Free(work_b);
    }
    return 0;
}

static int parse_pattern(
    PyObject* object,
    const TokenSuffixArray* self,
    Pattern* pattern) {
    pattern->data = nullptr;
    pattern->size = 0;

    if (PyIndex_Check(object) && !PyObject_CheckBuffer(object)
        && !PySequence_Check(object)) {
        std::uint32_t value;
        if (token_from_python(object, self->domain_signed, &value) < 0) {
            return -1;
        }
        pattern->data = static_cast<std::uint32_t*>(
            PyMem_Malloc(sizeof(std::uint32_t)));
        if (pattern->data == nullptr) {
            PyErr_NoMemory();
            return -1;
        }
        pattern->data[0] = value;
        pattern->size = 1;
        return 0;
    }

    if (PyObject_CheckBuffer(object)) {
        Py_buffer view;
        if (PyObject_GetBuffer(
                object, &view, PyBUF_FORMAT | PyBUF_ND | PyBUF_STRIDES) < 0) {
            return -1;
        }
        int is_signed = 0;
        int needs_swap = 0;
        if (view.ndim != 1
            || parse_integer_format(view, &is_signed, &needs_swap) < 0) {
            if (view.ndim != 1) {
                PyErr_Format(
                    PyExc_TypeError,
                    "Substring buffer must be one-dimensional, got ndim=%d",
                    view.ndim);
            }
            PyBuffer_Release(&view);
            return -1;
        }

        const Py_ssize_t length = view.shape == nullptr
            ? view.len / view.itemsize
            : view.shape[0];
        if (length < 0 || length > static_cast<Py_ssize_t>(UINT32_MAX)) {
            PyBuffer_Release(&view);
            PyErr_SetString(PyExc_OverflowError, "Substring is too long");
            return -1;
        }
        const Py_ssize_t stride = view.strides == nullptr
            ? view.itemsize
            : view.strides[0];
        if (length != 0) {
            pattern->data = static_cast<std::uint32_t*>(
                PyMem_Malloc(
                    static_cast<std::size_t>(length) * sizeof(std::uint32_t)));
            if (pattern->data == nullptr) {
                PyBuffer_Release(&view);
                PyErr_NoMemory();
                return -1;
            }
        }

        for (Py_ssize_t i = 0; i < length; ++i) {
            std::uint32_t raw;
            std::memcpy(
                &raw,
                static_cast<const unsigned char*>(view.buf) + i * stride,
                sizeof(raw));
            if (needs_swap) raw = swap_u32(raw);
            long long value = is_signed
                ? static_cast<long long>(static_cast<std::int32_t>(raw))
                : static_cast<long long>(raw);
            if (self->domain_signed) {
                if (value < static_cast<long long>(INT32_MIN)
                    || value > static_cast<long long>(INT32_MAX)) {
                    PyMem_Free(pattern->data);
                    PyBuffer_Release(&view);
                    PyErr_SetString(
                        PyExc_OverflowError,
                        "Substring TokenID is outside the index's signed 32-bit domain");
                    return -1;
                }
                pattern->data[i] =
                    static_cast<std::uint32_t>(static_cast<std::int32_t>(value))
                    ^ 0x80000000u;
            } else {
                if (value < 0 || value > static_cast<long long>(UINT32_MAX)) {
                    PyMem_Free(pattern->data);
                    PyBuffer_Release(&view);
                    PyErr_SetString(
                        PyExc_OverflowError,
                        "Substring TokenID is outside the index's unsigned 32-bit domain");
                    return -1;
                }
                pattern->data[i] = static_cast<std::uint32_t>(value);
            }
        }
        PyBuffer_Release(&view);
        pattern->size = static_cast<std::size_t>(length);
        return 0;
    }

    PyObject* fast = PySequence_Fast(
        object, "Substring must be an iterable of TokenID integers");
    if (fast == nullptr) return -1;
    const Py_ssize_t length = PySequence_Fast_GET_SIZE(fast);
    if (length > static_cast<Py_ssize_t>(UINT32_MAX)) {
        Py_DECREF(fast);
        PyErr_SetString(PyExc_OverflowError, "Substring is too long");
        return -1;
    }
    if (length != 0) {
        pattern->data = static_cast<std::uint32_t*>(
            PyMem_Malloc(
                static_cast<std::size_t>(length) * sizeof(std::uint32_t)));
        if (pattern->data == nullptr) {
            Py_DECREF(fast);
            PyErr_NoMemory();
            return -1;
        }
    }
    PyObject** items = PySequence_Fast_ITEMS(fast);
    for (Py_ssize_t i = 0; i < length; ++i) {
        if (token_from_python(items[i], self->domain_signed, &pattern->data[i]) < 0) {
            PyMem_Free(pattern->data);
            Py_DECREF(fast);
            return -1;
        }
    }
    Py_DECREF(fast);
    pattern->size = static_cast<std::size_t>(length);
    return 0;
}

static void free_pattern(Pattern* pattern) {
    PyMem_Free(pattern->data);
    pattern->data = nullptr;
    pattern->size = 0;
}

static int suffix_compare_pattern(
    const TokenSuffixArray* self,
    std::uint32_t suffix,
    const std::uint32_t* pattern,
    std::size_t pattern_size) {
    for (std::size_t i = 0; i < pattern_size; ++i) {
        if (static_cast<std::size_t>(suffix) + i >= self->n) return -1;
        const std::uint32_t left =
            token_at(self, suffix + static_cast<std::uint32_t>(i));
        if (left != pattern[i]) return left < pattern[i] ? -1 : 1;
    }
    return 0;
}

static void find_interval(
    const TokenSuffixArray* self,
    const Pattern& pattern,
    std::uint32_t* begin,
    std::uint32_t* end) {
    if (pattern.size == 0 || pattern.size > self->n) {
        *begin = 0;
        *end = 0;
        return;
    }

    std::size_t low = 0;
    std::size_t high = self->n;
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        if (suffix_compare_pattern(
                self, self->sa[middle], pattern.data, pattern.size) < 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    const std::size_t first = low;

    high = self->n;
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        if (suffix_compare_pattern(
                self, self->sa[middle], pattern.data, pattern.size) <= 0) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    *begin = static_cast<std::uint32_t>(first);
    *end = static_cast<std::uint32_t>(low);
}

static PyObject* TokenSuffixArray_substring_count(
    TokenSuffixArray* self,
    PyObject* argument) {
    Pattern pattern;
    if (parse_pattern(argument, self, &pattern) < 0) return nullptr;
    std::uint32_t begin;
    std::uint32_t end;
    find_interval(self, pattern, &begin, &end);
    free_pattern(&pattern);
    return PyLong_FromUnsignedLong(end - begin);
}

static PyObject* TokenSuffixArray_substring_offsets(
    TokenSuffixArray* self,
    PyObject* argument) {
    Pattern pattern;
    if (parse_pattern(argument, self, &pattern) < 0) return nullptr;
    std::uint32_t begin;
    std::uint32_t end;
    find_interval(self, pattern, &begin, &end);
    const std::size_t count = static_cast<std::size_t>(end - begin);
    free_pattern(&pattern);

    if (count == 0) return PyList_New(0);
    std::uint32_t* positions = static_cast<std::uint32_t*>(
        PyMem_Malloc(count * sizeof(std::uint32_t)));
    if (positions == nullptr) {
        PyErr_NoMemory();
        return nullptr;
    }
    std::memcpy(positions, self->sa + begin, count * sizeof(std::uint32_t));
    std::sort(positions, positions + count);

    PyObject* list = PyList_New(static_cast<Py_ssize_t>(count));
    if (list == nullptr) {
        PyMem_Free(positions);
        return nullptr;
    }
    for (std::size_t i = 0; i < count; ++i) {
        PyObject* value = PyLong_FromUnsignedLong(positions[i]);
        if (value == nullptr) {
            PyMem_Free(positions);
            Py_DECREF(list);
            return nullptr;
        }
        PyList_SET_ITEM(list, static_cast<Py_ssize_t>(i), value);
    }
    PyMem_Free(positions);
    return list;
}

static PyObject* TokenSuffixArray_substring_counts(
    TokenSuffixArray* self,
    PyObject* argument) {
    PyObject* fast = PySequence_Fast(
        argument, "substring_counts expects an iterable of substrings");
    if (fast == nullptr) return nullptr;
    const Py_ssize_t count = PySequence_Fast_GET_SIZE(fast);
    PyObject* output = PyList_New(count);
    if (output == nullptr) {
        Py_DECREF(fast);
        return nullptr;
    }
    PyObject** items = PySequence_Fast_ITEMS(fast);
    for (Py_ssize_t i = 0; i < count; ++i) {
        Pattern pattern;
        if (parse_pattern(items[i], self, &pattern) < 0) {
            Py_DECREF(fast);
            Py_DECREF(output);
            return nullptr;
        }
        std::uint32_t begin;
        std::uint32_t end;
        find_interval(self, pattern, &begin, &end);
        free_pattern(&pattern);
        PyObject* value = PyLong_FromUnsignedLong(end - begin);
        if (value == nullptr) {
            Py_DECREF(fast);
            Py_DECREF(output);
            return nullptr;
        }
        PyList_SET_ITEM(output, i, value);
    }
    Py_DECREF(fast);
    return output;
}

static PyObject* TokenSuffixArray_substring_offsets_batch(
    TokenSuffixArray* self,
    PyObject* argument) {
    PyObject* fast = PySequence_Fast(
        argument, "substring_offsets_batch expects an iterable of substrings");
    if (fast == nullptr) return nullptr;
    const Py_ssize_t count = PySequence_Fast_GET_SIZE(fast);
    PyObject* output = PyList_New(count);
    if (output == nullptr) {
        Py_DECREF(fast);
        return nullptr;
    }
    PyObject** items = PySequence_Fast_ITEMS(fast);
    for (Py_ssize_t i = 0; i < count; ++i) {
        PyObject* offsets = TokenSuffixArray_substring_offsets(self, items[i]);
        if (offsets == nullptr) {
            Py_DECREF(fast);
            Py_DECREF(output);
            return nullptr;
        }
        PyList_SET_ITEM(output, i, offsets);
    }
    Py_DECREF(fast);
    return output;
}

static PyObject* TokenSuffixArray_maximal_repeat(
    TokenSuffixArray* self,
    PyObject* args,
    PyObject* kwargs) {
    static const char* keywords[] = {"min_length", "strict", nullptr};
    PyObject* min_length_object = nullptr;
    int strict = 0;
    if (PyArg_ParseTupleAndKeywords(
            args,
            kwargs,
            "|O$p:maximal_repeat",
            const_cast<char**>(keywords),
            &min_length_object,
            &strict) < 0) {
        return nullptr;
    }

    unsigned long minimum = 1;
    if (min_length_object != nullptr && min_length_object != Py_None) {
        minimum = PyLong_AsUnsignedLong(min_length_object);
        if (PyErr_Occurred()) {
            PyErr_Clear();
            PyErr_SetString(
                PyExc_ValueError,
                "min_length must be a non-negative integer");
            return nullptr;
        }
    }
    if (self->n < 2) Py_RETURN_NONE;

    std::uint32_t best_length = 0;
    std::uint32_t best_start = UINT32_MAX;
    std::uint32_t best_other = UINT32_MAX;
    for (std::uint32_t i = 1; i < self->n; ++i) {
        const std::uint32_t length = self->lcp[i];
        if (length < minimum) continue;
        if (strict && minimum != 0 && length == minimum) continue;
        const std::uint32_t left = self->sa[i - 1];
        const std::uint32_t right = self->sa[i];
        const std::uint32_t first = std::min(left, right);
        const std::uint32_t second = std::max(left, right);
        if (length > best_length
            || (length == best_length && first < best_start)
            || (length == best_length && first == best_start
                && second < best_other)) {
            best_length = length;
            best_start = first;
            best_other = second;
        }
    }
    if (best_length == 0) Py_RETURN_NONE;
    return Py_BuildValue(
        "(II)", static_cast<unsigned int>(best_start),
        static_cast<unsigned int>(best_length));
}

static PyObject* TokenSuffixArray_maximal_repeat_pair(
    TokenSuffixArray* self,
    PyObject* args,
    PyObject* kwargs) {
    static const char* keywords[] = {"min_length", "strict", nullptr};
    PyObject* min_length_object = nullptr;
    int strict = 0;
    if (PyArg_ParseTupleAndKeywords(
            args,
            kwargs,
            "|O$p:maximal_repeat_pair",
            const_cast<char**>(keywords),
            &min_length_object,
            &strict) < 0) {
        return nullptr;
    }

    unsigned long minimum = 1;
    if (min_length_object != nullptr && min_length_object != Py_None) {
        minimum = PyLong_AsUnsignedLong(min_length_object);
        if (PyErr_Occurred()) {
            PyErr_Clear();
            PyErr_SetString(
                PyExc_ValueError,
                "min_length must be a non-negative integer");
            return nullptr;
        }
    }
    if (self->n < 2) Py_RETURN_NONE;

    std::uint32_t best_length = 0;
    std::uint32_t best_first = UINT32_MAX;
    std::uint32_t best_second = UINT32_MAX;
    for (std::uint32_t i = 1; i < self->n; ++i) {
        const std::uint32_t length = self->lcp[i];
        if (length < minimum) continue;
        if (strict && minimum != 0 && length == minimum) continue;
        const std::uint32_t left = self->sa[i - 1];
        const std::uint32_t right = self->sa[i];
        const std::uint32_t first = std::min(left, right);
        const std::uint32_t second = std::max(left, right);
        if (length > best_length
            || (length == best_length && first < best_first)
            || (length == best_length && first == best_first
                && second < best_second)) {
            best_length = length;
            best_first = first;
            best_second = second;
        }
    }
    if (best_length == 0) Py_RETURN_NONE;
    return Py_BuildValue(
        "(III)", static_cast<unsigned int>(best_first),
        static_cast<unsigned int>(best_second),
        static_cast<unsigned int>(best_length));
}

static PyObject* TokenSuffixArray_get_suffix_array(
    TokenSuffixArray* self,
    void*) {
    PyObject* list = PyList_New(self->n);
    if (list == nullptr) return nullptr;
    for (std::uint32_t i = 0; i < self->n; ++i) {
        PyObject* value = PyLong_FromUnsignedLong(self->sa[i]);
        if (value == nullptr) {
            Py_DECREF(list);
            return nullptr;
        }
        PyList_SET_ITEM(list, i, value);
    }
    return list;
}

static PyObject* TokenSuffixArray_get_lcp(
    TokenSuffixArray* self,
    void*) {
    PyObject* list = PyList_New(self->n);
    if (list == nullptr) return nullptr;
    for (std::uint32_t i = 0; i < self->n; ++i) {
        PyObject* value = PyLong_FromUnsignedLong(self->lcp[i]);
        if (value == nullptr) {
            Py_DECREF(list);
            return nullptr;
        }
        PyList_SET_ITEM(list, i, value);
    }
    return list;
}

static PyObject* TokenSuffixArray_get_length(
    TokenSuffixArray* self,
    void*) {
    return PyLong_FromUnsignedLong(self->n);
}

static PyObject* TokenSuffixArray_new(
    PyTypeObject* type,
    PyObject* args,
    PyObject* kwargs) {
    static const char* keywords[] = {"tokens", nullptr};
    PyObject* tokens = nullptr;
    if (PyArg_ParseTupleAndKeywords(
            args,
            kwargs,
            "O:SuffixArray",
            const_cast<char**>(keywords),
            &tokens) < 0) {
        return nullptr;
    }

    TokenSuffixArray* self =
        reinterpret_cast<TokenSuffixArray*>(type->tp_alloc(type, 0));
    if (self == nullptr) return nullptr;
    self->sa = nullptr;
    self->lcp = nullptr;
    self->owned_tokens = nullptr;
    self->has_view = 0;
    std::memset(&self->view, 0, sizeof(self->view));

    if (prepare_input(tokens, self) < 0) {
        Py_DECREF(self);
        return nullptr;
    }

    if (allocate_and_build(self) < 0) {
        Py_DECREF(self);
        return nullptr;
    }
    return reinterpret_cast<PyObject*>(self);
}

static void TokenSuffixArray_dealloc(TokenSuffixArray* self) {
    PyMem_Free(self->sa);
    PyMem_Free(self->lcp);
    PyMem_Free(self->owned_tokens);
    if (self->has_view) PyBuffer_Release(&self->view);
    Py_TYPE(self)->tp_free(reinterpret_cast<PyObject*>(self));
}

static PyMethodDef TokenSuffixArray_methods[] = {
    {
        "substring_count",
        reinterpret_cast<PyCFunction>(TokenSuffixArray_substring_count),
        METH_O,
        "Return the number of overlapping occurrences of a token substring.",
    },
    {
        "substring_offsets",
        reinterpret_cast<PyCFunction>(TokenSuffixArray_substring_offsets),
        METH_O,
        "Return all overlapping start offsets of a token substring, ascending.",
    },
    {
        "substring_counts",
        reinterpret_cast<PyCFunction>(TokenSuffixArray_substring_counts),
        METH_O,
        "Return occurrence counts for a batch of token substrings.",
    },
    {
        "substring_offsets_batch",
        reinterpret_cast<PyCFunction>(TokenSuffixArray_substring_offsets_batch),
        METH_O,
        "Return occurrence offsets for a batch of token substrings.",
    },
    {
        "maximal_repeat",
        reinterpret_cast<PyCFunction>(TokenSuffixArray_maximal_repeat),
        METH_VARARGS | METH_KEYWORDS,
        "Return (start, length) for the longest repeated interval.",
    },
    {
        "maximal_repeat_pair",
        reinterpret_cast<PyCFunction>(TokenSuffixArray_maximal_repeat_pair),
        METH_VARARGS | METH_KEYWORDS,
        "Return (start1, start2, length) for the leftmost longest repeated pair.",
    },
    {nullptr, nullptr, 0, nullptr},
};

static PyGetSetDef TokenSuffixArray_getset[] = {
    {
        const_cast<char*>("suffix_array"),
        reinterpret_cast<getter>(TokenSuffixArray_get_suffix_array),
        nullptr,
        const_cast<char*>("Suffix array in lexicographic order."),
        nullptr,
    },
    {
        const_cast<char*>("lcp"),
        reinterpret_cast<getter>(TokenSuffixArray_get_lcp),
        nullptr,
        const_cast<char*>("LCP array aligned with suffix_array."),
        nullptr,
    },
    {
        const_cast<char*>("length"),
        reinterpret_cast<getter>(TokenSuffixArray_get_length),
        nullptr,
        const_cast<char*>("Number of indexed tokens."),
        nullptr,
    },
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};

static PyTypeObject TokenSuffixArrayType = {
    PyVarObject_HEAD_INIT(nullptr, 0)
};

static PyMethodDef module_methods[] = {
    {nullptr, nullptr, 0, nullptr},
};

static struct PyModuleDef module_definition = {
    PyModuleDef_HEAD_INIT,
    "_native",
    "Native suffix-array acceleration for TokenID sequences.",
    -1,
    module_methods,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

}  // namespace

PyMODINIT_FUNC PyInit__native(void) {
    TokenSuffixArrayType.tp_name = "suffix_array._native.SuffixArray";
    TokenSuffixArrayType.tp_basicsize = sizeof(TokenSuffixArray);
    TokenSuffixArrayType.tp_dealloc =
        reinterpret_cast<destructor>(TokenSuffixArray_dealloc);
    TokenSuffixArrayType.tp_flags =
        Py_TPFLAGS_DEFAULT | Py_TPFLAGS_BASETYPE;
    TokenSuffixArrayType.tp_doc = "Native TokenID suffix array index.";
    TokenSuffixArrayType.tp_methods = TokenSuffixArray_methods;
    TokenSuffixArrayType.tp_getset = TokenSuffixArray_getset;
    TokenSuffixArrayType.tp_new = TokenSuffixArray_new;
    if (PyType_Ready(&TokenSuffixArrayType) < 0) return nullptr;
    PyObject* module = PyModule_Create(&module_definition);
    if (module == nullptr) return nullptr;
    Py_INCREF(reinterpret_cast<PyObject*>(&TokenSuffixArrayType));
    if (PyModule_AddObject(
            module,
            "SuffixArray",
            reinterpret_cast<PyObject*>(&TokenSuffixArrayType)) < 0) {
        Py_DECREF(reinterpret_cast<PyObject*>(&TokenSuffixArrayType));
        Py_DECREF(module);
        return nullptr;
    }
    PyModule_AddStringConstant(module, "__backend__", "native-c++");
    return module;
}
