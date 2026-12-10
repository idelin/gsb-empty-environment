/*
 * Minimal subset of the stable Node-API C ABI, declared from the public
 * node_api.h contract. The host node binary exports every _napi_* symbol,
 * so the addon is linked with undefined-symbol lookup at load time.
 */
#ifndef MIN_NODE_API_H
#define MIN_NODE_API_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define NAPI_VERSION 9
#define NAPI_MODULE_VERSION 1
#define NAPI_DEFAULT 0

typedef enum {
  napi_default = 0,
  napi_writable = 1 << 0,
  napi_enumerable = 1 << 1,
  napi_configurable = 1 << 2,
  napi_static = 1 << 10
} napi_property_attributes;

typedef enum {
  napi_undefined,
  napi_null,
  napi_boolean,
  napi_number,
  napi_string,
  napi_symbol,
  napi_object,
  napi_function,
  napi_external,
  napi_bigint
} napi_valuetype;

typedef enum {
  napi_int8_array,
  napi_uint8_array,
  napi_uint8_clamped_array,
  napi_int16_array,
  napi_uint16_array,
  napi_int32_array,
  napi_uint32_array,
  napi_float32_array,
  napi_float64_array,
  napi_bigint64_array,
  napi_biguint64_array
} napi_typedarray_type;

typedef enum {
  napi_ok,
  napi_invalid_arg,
  napi_object_expected,
  napi_string_expected,
  napi_name_expected,
  napi_function_expected,
  napi_number_expected,
  napi_boolean_expected,
  napi_array_expected,
  napi_generic_failure,
  napi_pending_exception,
  napi_cancelled,
  napi_escape_called_twice,
  napi_handle_scope_mismatch,
  napi_callback_scope_mismatch,
  napi_queue_full,
  napi_closing,
  napi_bigint_expected,
  napi_date_expected,
  napi_arraybuffer_expected,
  napi_detachable_arraybuffer_expected,
  napi_would_deadlock
} napi_status;

typedef struct napi_env__ *napi_env;
typedef struct napi_value__ *napi_value;
typedef struct napi_ref__ *napi_ref;
typedef struct napi_handle_scope__ *napi_handle_scope;
typedef struct napi_escapable_handle_scope__ *napi_escapable_handle_scope;
typedef struct napi_callback_scope__ *napi_callback_scope;
typedef struct napi_callback_info__ *napi_callback_info;
typedef struct napi_deferred__ *napi_deferred;
typedef struct napi_async_work__ *napi_async_work;

typedef napi_value (*napi_callback)(napi_env env, napi_callback_info info);
typedef void (*napi_finalize)(napi_env env, void *finalize_data, void *finalize_hint);

typedef struct {
  const char *utf8name;
  napi_callback method;
  napi_callback getter;
  napi_callback setter;
  napi_value value;
  napi_property_attributes attributes;
  void *data;
} napi_property_descriptor;

typedef struct {
  int nm_version;
  unsigned int nm_flags;
  const char *nm_filename;
  napi_value (*nm_register_func)(napi_env env, napi_value exports);
  const char *nm_modname;
  void *nm_priv;
  void *reserved[4];
} napi_module;

#define NAPI_MODULE(modname, regfunc)                                              \
  static napi_module _napi_module = {                                              \
    NAPI_MODULE_VERSION, 0, 0, regfunc, modname, 0, {0}                            \
  };                                                                               \
  __attribute__((constructor)) static void _napi_register(void) {                  \
    napi_module_register(&_napi_module);                                           \
  }

#define NAPI_AUTO_LENGTH SIZE_MAX

extern void napi_module_register(napi_module *mod);

/* Lifecycle / scopes */
extern napi_status napi_open_handle_scope(napi_env env, napi_handle_scope *result);
extern napi_status napi_close_handle_scope(napi_env env, napi_handle_scope scope);
extern napi_status napi_open_escapable_handle_scope(napi_env env, napi_escapable_handle_scope *result);
extern napi_status napi_close_escapable_handle_scope(napi_env env, napi_escapable_handle_scope scope);

/* Error handling */
extern napi_status napi_throw(napi_env env, napi_value error);
extern napi_status napi_throw_error(napi_env env, const char *code, const char *msg);
extern napi_status napi_throw_type_error(napi_env env, const char *code, const char *msg);
extern napi_status napi_throw_range_error(napi_env env, const char *code, const char *msg);
extern napi_status napi_is_exception_pending(napi_env env, bool *result);
extern napi_status napi_create_error(napi_env env, napi_value code, napi_value msg, napi_value *result);
extern napi_status napi_create_type_error(napi_env env, napi_value code, napi_value msg, napi_value *result);
extern napi_status napi_create_range_error(napi_env env, napi_value code, napi_value msg, napi_value *result);

/* Primitive coercion / extraction */
extern napi_status napi_coerce_to_bool(napi_env env, napi_value value, napi_value *result);
extern napi_status napi_coerce_to_number(napi_env env, napi_value value, napi_value *result);
extern napi_status napi_coerce_to_object(napi_env env, napi_value value, napi_value *result);
extern napi_status napi_coerce_to_string(napi_env env, napi_value value, napi_value *result);
extern napi_status napi_get_value_double(napi_env env, napi_value value, double *result);
extern napi_status napi_get_value_int32(napi_env env, napi_value value, int32_t *result);
extern napi_status napi_get_value_uint32(napi_env env, napi_value value, uint32_t *result);
extern napi_status napi_get_value_int64(napi_env env, napi_value value, int64_t *result);
extern napi_status napi_get_value_bool(napi_env env, napi_value value, bool *result);
extern napi_status napi_typeof(napi_env env, napi_value value, napi_valuetype *result);
extern napi_status napi_strict_equals(napi_env env, napi_value lhs, napi_value rhs, bool *result);
extern napi_status napi_instanceof(napi_env env, napi_value object, napi_value constructor, bool *result);
extern napi_status napi_is_array(napi_env env, napi_value value, bool *result);
extern napi_status napi_is_error(napi_env env, napi_value value, bool *result);
extern napi_status napi_is_typedarray(napi_env env, napi_value value, bool *result);
extern napi_status napi_is_arraybuffer(napi_env env, napi_value value, bool *result);
extern napi_status napi_is_promise(napi_env env, napi_value value, bool *result);

/* Creation of JS values */
extern napi_status napi_create_object(napi_env env, napi_value *result);
extern napi_status napi_create_array(napi_env env, napi_value *result);
extern napi_status napi_create_array_with_length(napi_env env, size_t length, napi_value *result);
extern napi_status napi_create_double(napi_env env, double value, napi_value *result);
extern napi_status napi_create_int32(napi_env env, int32_t value, napi_value *result);
extern napi_status napi_create_uint32(napi_env env, uint32_t value, napi_value *result);
extern napi_status napi_create_int64(napi_env env, int64_t value, napi_value *result);
extern napi_status napi_create_bigint_int64(napi_env env, int64_t value, napi_value *result);
extern napi_status napi_create_bigint_uint64(napi_env env, uint64_t value, napi_value *result);
extern napi_status napi_create_boolean(napi_env env, bool value, napi_value *result);
extern napi_status napi_get_boolean(napi_env env, bool value, napi_value *result);
extern napi_status napi_get_null(napi_env env, napi_value *result);
extern napi_status napi_get_undefined(napi_env env, napi_value *result);
extern napi_status napi_get_global(napi_env env, napi_value *result);
extern napi_status napi_create_string_utf8(napi_env env, const char *str, size_t length, napi_value *result);
extern napi_status napi_create_string_latin1(napi_env env, const char *str, size_t length, napi_value *result);

/* Object / array properties */
extern napi_status napi_get_named_property(napi_env env, napi_value object, const char *utf8name, napi_value *result);
extern napi_status napi_set_named_property(napi_env env, napi_value object, const char *utf8name, napi_value value);
extern napi_status napi_has_named_property(napi_env env, napi_value object, const char *utf8name, bool *result);
extern napi_status napi_get_element(napi_env env, napi_value object, uint32_t index, napi_value *result);
extern napi_status napi_set_element(napi_env env, napi_value object, uint32_t index, napi_value value);
extern napi_status napi_has_element(napi_env env, napi_value object, uint32_t index, bool *result);
extern napi_status napi_delete_element(napi_env env, napi_value object, uint32_t index);
extern napi_status napi_get_array_length(napi_env env, napi_value value, uint32_t *result);
extern napi_status napi_define_properties(napi_env env, napi_value object, size_t property_count, const napi_property_descriptor *properties);

/* Functions */
extern napi_status napi_create_function(napi_env env, const char *utf8name, size_t length, napi_callback cb, void *data, napi_value *result);
extern napi_status napi_call_function(napi_env env, napi_value recv, napi_value func, size_t argc, const napi_value *argv, napi_value *result);
extern napi_status napi_get_cb_info(napi_env env, napi_callback_info cbinfo, size_t *argc, napi_value *argv, napi_value *this_arg, void **data);
extern napi_status napi_new_instance(napi_env env, napi_value constructor, size_t argc, const napi_value *argv, napi_value *result);

/* Typed arrays / ArrayBuffers */
extern napi_status napi_create_arraybuffer(napi_env env, size_t byte_length, void **data, napi_value *result);
extern napi_status napi_create_external_arraybuffer(napi_env env, void *data, size_t byte_length, napi_finalize finalize_cb, void *finalize_hint, napi_value *result);
extern napi_status napi_get_arraybuffer_info(napi_env env, napi_value value, void **data, size_t *byte_length);
extern napi_status napi_create_typedarray(napi_env env, napi_typedarray_type type, size_t length, napi_value arraybuffer, size_t byte_offset, napi_value *result);
extern napi_status napi_get_typedarray_info(napi_env env, napi_value value, napi_typedarray_type *type, size_t *length, void **data, napi_value *arraybuffer, size_t *byte_offset);
extern napi_status napi_create_dataview(napi_env env, size_t length, napi_value arraybuffer, size_t byte_offset, napi_value *result);
extern napi_status napi_get_dataview_info(napi_env env, napi_value value, size_t *bytelength, void **data, napi_value *arraybuffer, size_t *byte_offset);

/* References */
extern napi_status napi_create_reference(napi_env env, napi_value value, uint32_t initial_refcount, napi_ref *result);
extern napi_status napi_delete_reference(napi_env env, napi_ref ref);
extern napi_status napi_reference_ref(napi_env env, napi_ref ref, uint32_t *result);
extern napi_status napi_reference_unref(napi_env env, napi_ref ref, uint32_t *result);
extern napi_status napi_get_reference_value(napi_env env, napi_ref ref, napi_value *result);

/* External values / finalizers */
extern napi_status napi_create_external(napi_env env, void *data, napi_finalize finalize_cb, void *finalize_hint, napi_value *result);
extern napi_status napi_get_value_external(napi_env env, napi_value value, void **result);
extern napi_status napi_add_finalizer(napi_env env, napi_value js_object, void *native_object, napi_finalize finalize_cb, void *finalize_hint, napi_ref *result);
extern napi_status napi_wrap(napi_env env, napi_value js_object, void *native_object, napi_finalize finalize_cb, void *finalize_hint, napi_ref *result);
extern napi_status napi_unwrap(napi_env env, napi_value js_object, void **result);

/* Misc */
extern napi_status napi_object_freeze(napi_env env, napi_value object);
extern napi_status napi_object_seal(napi_env env, napi_value object);
extern napi_status napi_fatal_exception(napi_env env, napi_value err);
extern napi_status napi_get_version(napi_env env, uint32_t *result);
extern napi_status napi_adjust_external_memory(napi_env env, int64_t change_in_bytes, int64_t *adjusted_value);

#endif
