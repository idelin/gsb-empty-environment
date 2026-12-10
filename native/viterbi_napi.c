#include "../deps/node_api.h"
#include "viterbi_kernel.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef enum { VIT_KIND_ERROR, VIT_KIND_TYPE, VIT_KIND_RANGE } vit_error_kind;

static void throw_js(napi_env env, vit_error_kind code_kind, const char *msg) {
  if (code_kind == VIT_KIND_ERROR) {
    napi_throw_error(env, "ERR_VITERBI", msg);
  } else if (code_kind == VIT_KIND_RANGE) {
    napi_throw_range_error(env, "ERR_VITERBI_RANGE", msg);
  } else {
    napi_throw_type_error(env, "ERR_VITERBI_TYPE", msg);
  }
}

static napi_value fail(napi_env env, vit_error_kind kind, const char *msg) {
  throw_js(env, kind, msg);
  return 0;
}

static double *transpose_dense(const double *src, size_t K) {
  double *dst = (double *)malloc(K * K * sizeof(double));
  if (!dst) return 0;
  for (size_t from = 0; from < K; from++) {
    for (size_t to = 0; to < K; to++) {
      dst[to * K + from] = src[from * K + to];
    }
  }
  return dst;
}

typedef struct {
  const double *data;
  size_t length;
  size_t byte_offset;
} f64_view;

static int read_f64(napi_env env, napi_value value, f64_view *out, const char *label) {
  bool is_ta = false;
  napi_is_typedarray(env, value, &is_ta);
  if (!is_ta) {
    throw_js(env, VIT_KIND_TYPE, label);
    return 0;
  }
  napi_typedarray_type type;
  size_t length;
  void *data;
  napi_value ab;
  size_t byte_offset;
  napi_get_typedarray_info(env, value, &type, &length, &data, &ab, &byte_offset);
  if (type != napi_float64_array) {
    throw_js(env, VIT_KIND_TYPE, label);
    return 0;
  }
  if (byte_offset % 8 != 0) {
    char buf[160];
    snprintf(buf, sizeof(buf), "%s byteOffset must be 8-byte aligned", label);
    throw_js(env, VIT_KIND_RANGE, buf);
    return 0;
  }
  out->data = (const double *)data;
  out->length = length;
  out->byte_offset = byte_offset;
  return 1;
}

typedef struct {
  const int32_t *data;
  size_t length;
} i32_view;

static int read_i32(napi_env env, napi_value value, i32_view *out, const char *label) {
  bool is_ta = false;
  napi_is_typedarray(env, value, &is_ta);
  if (!is_ta) {
    throw_js(env, VIT_KIND_TYPE, label);
    return 0;
  }
  napi_typedarray_type type;
  size_t length;
  void *data;
  napi_value ab;
  size_t byte_offset;
  napi_get_typedarray_info(env, value, &type, &length, &data, &ab, &byte_offset);
  if (type != napi_int32_array) {
    throw_js(env, VIT_KIND_TYPE, label);
    return 0;
  }
  if (byte_offset % 4 != 0) {
    char buf[160];
    snprintf(buf, sizeof(buf), "%s byteOffset must be 4-byte aligned", label);
    throw_js(env, VIT_KIND_RANGE, buf);
    return 0;
  }
  out->data = (const int32_t *)data;
  out->length = length;
  return 1;
}

static napi_value DecodeBatch(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value argv[3];
  napi_get_cb_info(env, info, &argc, argv, 0, 0);
  if (argc < 2) {
    return fail(env, VIT_KIND_TYPE,
                "viterbiDecodeBatch(sequences, trans[, options]) requires 2 or 3 arguments");
  }
  napi_value seq_val = argv[0];
  napi_value trans_val = argv[1];
  napi_value opts_val = argc >= 3 ? argv[2] : 0;

  bool is_array = false;
  napi_is_array(env, seq_val, &is_array);
  if (!is_array) {
    return fail(env, VIT_KIND_TYPE, "sequences must be an Array of Float64Array");
  }
  uint32_t batch = 0;
  napi_get_array_length(env, seq_val, &batch);
  if (batch == 0) {
    return fail(env, VIT_KIND_RANGE, "sequences batch must not be empty");
  }

  /* First sequence must be a non-empty aligned Float64Array; K comes from trans. */
  napi_value first;
  napi_get_element(env, seq_val, 0, &first);
  f64_view first_view;
  if (!read_f64(env, first, &first_view, "sequences[0] must be a Float64Array")) return 0;
  if (first_view.length == 0) {
    return fail(env, VIT_KIND_RANGE, "sequences[0] must contain at least one frame");
  }

  /* Transition matrix. */
  int sparse = 0;
  f64_view dense_view;
  f64_view sparse_data;
  i32_view sparse_indices;
  i32_view sparse_indptr;
  size_t K;

  bool trans_is_ta = false;
  napi_is_typedarray(env, trans_val, &trans_is_ta);
  if (trans_is_ta) {
    if (!read_f64(env, trans_val, &dense_view, "trans must be a Float64Array or CSR object")) return 0;
    size_t root = 0;
    while (root * root < dense_view.length) root++;
    K = root;
    if (K * K != dense_view.length) {
      return fail(env, VIT_KIND_RANGE, "dense trans length must be a perfect square K*K");
    }
    if (dense_view.length != K * K) {
      return fail(env, VIT_KIND_RANGE, "dense trans must have length K*K");
    }
  } else {
    napi_valuetype vtype;
    napi_typeof(env, trans_val, &vtype);
    if (vtype != napi_object && vtype != napi_function) {
      return fail(env, VIT_KIND_TYPE, "trans must be a Float64Array or a CSR object");
    }
    napi_value data_v, indices_v, indptr_v;
    napi_get_named_property(env, trans_val, "data", &data_v);
    napi_get_named_property(env, trans_val, "indices", &indices_v);
    napi_get_named_property(env, trans_val, "indptr", &indptr_v);
    if (!read_f64(env, data_v, &sparse_data, "trans.data must be a Float64Array")) return 0;
    if (!read_i32(env, indices_v, &sparse_indices, "trans.indices must be an Int32Array")) return 0;
    if (!read_i32(env, indptr_v, &sparse_indptr, "trans.indptr must be an Int32Array")) return 0;
    K = sparse_indptr.length - 1;
    if (K == 0) {
      return fail(env, VIT_KIND_RANGE, "sparse trans.indptr must define at least one state");
    }
    if (sparse_indptr.length != K + 1) {
      return fail(env, VIT_KIND_RANGE, "trans.indptr length must be numStates + 1");
    }
    if (sparse_indptr.data[0] != 0) {
      return fail(env, VIT_KIND_RANGE, "trans.indptr[0] must be 0");
    }
    for (size_t i = 1; i <= K; i++) {
      if (sparse_indptr.data[i] < sparse_indptr.data[i - 1]) {
        return fail(env, VIT_KIND_RANGE, "trans.indptr must be non-decreasing");
      }
    }
    if ((size_t)sparse_indptr.data[K] != sparse_indices.length) {
      return fail(env, VIT_KIND_RANGE, "trans.indptr[K] must equal indices.length");
    }
    if (sparse_data.length != sparse_indices.length) {
      return fail(env, VIT_KIND_RANGE, "trans.data length must equal trans.indices.length");
    }
    for (size_t i = 0; i < sparse_indices.length; i++) {
      int32_t j = sparse_indices.data[i];
      if (j < 0 || (size_t)j >= K) {
        return fail(env, VIT_KIND_RANGE, "trans.indices entries must be in [0, numStates)");
      }
    }
    sparse = 1;
  }

  for (uint32_t i = 0; i < batch; i++) {
    napi_value check_v;
    napi_get_element(env, seq_val, i, &check_v);
    f64_view check;
    char label[96];
    snprintf(label, sizeof(label), "sequences[%u] must be a Float64Array", i);
    if (!read_f64(env, check_v, &check, label)) return 0;
    if (check.length == 0) {
      snprintf(label, sizeof(label), "sequences[%u] must contain at least one frame", i);
      return fail(env, VIT_KIND_RANGE, label);
    }
    if (check.length % K != 0) {
      snprintf(label, sizeof(label),
               "sequences[%u] length must be a multiple of numStates K", i);
      return fail(env, VIT_KIND_RANGE, label);
    }
  }

  /* Initial probabilities. */
  double *initial_owned = 0;
  const double *initial = 0;
  f64_view initial_view;
  int have_initial = 0;
  if (opts_val) {
    napi_valuetype ot;
    napi_typeof(env, opts_val, &ot);
    if (ot != napi_object && ot != napi_function) {
      return fail(env, VIT_KIND_TYPE, "options must be an object");
    }
    bool has_initial = false;
    napi_has_named_property(env, opts_val, "initial", &has_initial);
    if (has_initial) {
      napi_value iv;
      napi_get_named_property(env, opts_val, "initial", &iv);
      napi_valuetype ivt;
      napi_typeof(env, iv, &ivt);
      if (ivt != napi_null && ivt != napi_undefined) {
        if (!read_f64(env, iv, &initial_view, "options.initial must be a Float64Array")) return 0;
        if (initial_view.length != K) {
          return fail(env, VIT_KIND_RANGE, "options.initial must have length K");
        }
        initial = initial_view.data;
        have_initial = 1;
      }
    }
  }
  if (!have_initial) {
    initial_owned = (double *)calloc(K, sizeof(double));
    if (!initial_owned) {
      return fail(env, VIT_KIND_ERROR, "out of memory allocating initial buffer");
    }
    initial = initial_owned;
  }

  /* Persistent scratch, grown only when a larger sequence appears. */
  size_t cap_T = 0;
  double *score_buf = 0;
  double *next_buf = 0;
  double *colbest_buf = 0;
  int32_t *backptr_buf = 0;
  double *dense_t = 0;
  if (!sparse) {
    dense_t = transpose_dense(dense_view.data, K);
    if (!dense_t) {
      free(initial_owned);
      return fail(env, VIT_KIND_ERROR, "out of memory transposing transition matrix");
    }
  }

  napi_value results;
  napi_create_array_with_length(env, batch, &results);

  int rc = VIT_OK;
  for (uint32_t i = 0; i < batch && rc == VIT_OK; i++) {
    napi_value seq_v;
    napi_get_element(env, seq_val, i, &seq_v);
    f64_view seq;
    char label[96];
    snprintf(label, sizeof(label), "sequences[%u] must be a Float64Array", i);
    if (!read_f64(env, seq_v, &seq, label)) { rc = VIT_ERR_INVALID; break; }
    size_t T = seq.length / K;

    if (T > cap_T) {
      free(score_buf);
      free(next_buf);
      free(backptr_buf);
      score_buf = (double *)malloc(K * sizeof(double));
      next_buf = (double *)malloc(K * sizeof(double));
      colbest_buf = (double *)malloc(K * sizeof(double));
      backptr_buf = (int32_t *)malloc((T - 1) * K * sizeof(int32_t) + sizeof(int32_t));
      if (!score_buf || !next_buf || !colbest_buf || !backptr_buf) {
        rc = VIT_ERR_MEMORY;
        break;
      }
      cap_T = T;
    }

    napi_value path_ab;
    void *path_data = 0;
    napi_create_arraybuffer(env, T * sizeof(int32_t), &path_data, &path_ab);
    napi_value path_ta;
    napi_create_typedarray(env, napi_int32_array, T, path_ab, 0, &path_ta);

    vit_job job;
    memset(&job, 0, sizeof(job));
    job.emission = seq.data;
    job.T = T;
    job.K = K;
    job.initial = initial;
    job.sparse = sparse;
    job.trans_data = sparse ? sparse_data.data : dense_t;
    job.trans_indices = sparse ? sparse_indices.data : 0;
    job.trans_indptr = sparse ? sparse_indptr.data : 0;
    job.path = (int32_t *)path_data;
    double final_score = 0;
    job.score_out = &final_score;

    rc = vit_run(&job, score_buf, next_buf, colbest_buf, backptr_buf);

    napi_value result_obj;
    napi_create_object(env, &result_obj);
    napi_value score_v;
    napi_create_double(env, final_score, &score_v);
    napi_set_named_property(env, result_obj, "score", score_v);
    napi_set_named_property(env, result_obj, "path", path_ta);
    napi_set_element(env, results, i, result_obj);
  }

  free(score_buf);
  free(next_buf);
  free(colbest_buf);
  free(backptr_buf);
  free(initial_owned);
  free(dense_t);

  if (rc != VIT_OK) {
    if (rc == VIT_ERR_MEMORY) {
      napi_throw_error(env, "ERR_VITERBI_MEMORY", "out of memory");
    }
    return 0;
  }
  return results;
}

static napi_value Init(napi_env env, napi_value exports) {
  napi_value fn;
  napi_create_function(env, "viterbiDecodeBatch", NAPI_AUTO_LENGTH, DecodeBatch, 0, &fn);
  napi_set_named_property(env, exports, "viterbiDecodeBatch", fn);
  return exports;
}

napi_value napi_register_module_v1(napi_env env, napi_value exports) {
  return Init(env, exports);
}
