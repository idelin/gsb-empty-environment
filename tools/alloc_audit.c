/*
 * alloc_audit.c — macOS DyLD interposition malloc counter for the
 * zero-dynamic-allocation-in-solve acceptance check.
 *
 * Build (CMake target oglp_alloc_audit, or):
 *   clang -O2 -dynamiclib tools/alloc_audit.c -o liboglp_alloc_audit.dylib
 * Use:
 *   DYLD_INSERT_LIBRARIES=$PWD/liboglp_alloc_audit.dylib ./oglp_bench ...
 * The bench resolves oglp_audit_malloc_calls()/oglp_audit_reset() via
 * dlsym(RTLD_DEFAULT) around each timed solve.
 */
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

static atomic_uint_fast64_t g_malloc_calls = 0;
static atomic_uint_fast64_t g_calloc_calls = 0;
static atomic_uint_fast64_t g_realloc_calls = 0;
static atomic_uint_fast64_t g_free_calls = 0;

static void* oglp_hook_malloc(size_t size) {
    atomic_fetch_add_explicit(&g_malloc_calls, 1, memory_order_relaxed);
    return malloc(size);
}

static void* oglp_hook_calloc(size_t n, size_t size) {
    atomic_fetch_add_explicit(&g_calloc_calls, 1, memory_order_relaxed);
    return calloc(n, size);
}

static void* oglp_hook_realloc(void* ptr, size_t size) {
    atomic_fetch_add_explicit(&g_realloc_calls, 1, memory_order_relaxed);
    return realloc(ptr, size);
}

static void oglp_hook_free(void* ptr) {
    atomic_fetch_add_explicit(&g_free_calls, 1, memory_order_relaxed);
    free(ptr);
}

#define OGLP_INTERPOSE(hook, symbol)                                            \
    __attribute__((used, section("__DATA,__interpose")))                       \
    static struct {                                                             \
        const void* replacement;                                                \
        const void* target;                                                     \
    } oglp_interpose_##symbol = {(const void*)(uintptr_t)&hook,                 \
                                (const void*)(uintptr_t)&symbol};

OGLP_INTERPOSE(oglp_hook_malloc, malloc)
OGLP_INTERPOSE(oglp_hook_calloc, calloc)
OGLP_INTERPOSE(oglp_hook_realloc, realloc)
OGLP_INTERPOSE(oglp_hook_free, free)

uint64_t oglp_audit_malloc_calls(void) {
    return (uint64_t)atomic_load_explicit(&g_malloc_calls, memory_order_relaxed) +
           (uint64_t)atomic_load_explicit(&g_calloc_calls, memory_order_relaxed) +
           (uint64_t)atomic_load_explicit(&g_realloc_calls, memory_order_relaxed);
}

uint64_t oglp_audit_free_calls(void) {
    return (uint64_t)atomic_load_explicit(&g_free_calls, memory_order_relaxed);
}

void oglp_audit_reset(void) {
    atomic_store_explicit(&g_malloc_calls, 0, memory_order_relaxed);
    atomic_store_explicit(&g_calloc_calls, 0, memory_order_relaxed);
    atomic_store_explicit(&g_realloc_calls, 0, memory_order_relaxed);
    atomic_store_explicit(&g_free_calls, 0, memory_order_relaxed);
}
