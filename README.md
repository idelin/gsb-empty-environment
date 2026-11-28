# ClassGuard

`classguard` is a dependency-free C++17 static library for validating untrusted
Java `.class` files before they reach a plugin sandbox or static analyzer. It
performs structural parsing, constant-pool graph validation, attribute boundary
auditing, and bytecode control-flow validation directly on big-endian class-file
bytes.

## Integration

```cpp
#include "classguard/class_file_validator.h"

std::vector<std::uint8_t> class_bytes = ReadUntrustedUpload();

classguard::ValidationOptions policy;
policy.max_stack_limit = 1024;   // optional gateway hardening
policy.max_locals_limit = 4096;

const classguard::ValidationResult result =
    classguard::validate_class(class_bytes, policy);

if (!result.ok()) {
    const classguard::Diagnostic& diagnostic = result.diagnostics.front();
    RejectUpload(diagnostic.code, diagnostic.offset, diagnostic.message);
}
```

The library never retains the input buffer. Validation is fail-fast and returns
the first structural or control-flow violation. Diagnostics contain an absolute
byte offset into the original class file.

Available entry points:

- `validate_class(const std::uint8_t*, std::size_t, options)`
- `validate_class(const std::vector<std::uint8_t>&, options)`
- `validate_class_file(const std::string&, options)`

`ValidationOptions` defaults to the JVMS `u2` limits for `max_stack` and
`max_locals`, a 65535-byte code limit, and a 64 MiB file limit. Gateways should
tighten the stack/local/code limits to their own plugin policy.

## Validation Coverage

**Class header and constant pool**

- `0xCAFEBABE` magic, major version 45..66, and `constant_pool_count >= 1`.
- All JVMS constant pool tags 1, 3-12, and 15-20, including two-slot
  `Long`/`Double`.
- Modified UTF-8 structure, raw NUL rejection, and truncated/overlong sequence
  rejection.
- Tag-correct internal references, including `MethodHandle` reference-kind
  rules, class/name-and-type references, method types, dynamic constants,
  modules, and packages.
- Iterative directed-graph traversal over constant-pool references to reject
  indirect cycles without recursive stack growth.

**Class, member, and attribute boundaries**

- Class, field, and method access-flag combinations, valid `this_class` and
  `super_class`, distinct this/super entries, and duplicate interfaces by both
  constant index and class name.
- Field and method name/descriptor references.
- Strict attribute-length consumption for `Code`, `Exceptions`,
  `BootstrapMethods`, `ConstantValue`, `StackMapTable`, `LineNumberTable`,
  `LocalVariableTable`, `LocalVariableTypeTable`, `InnerClasses`,
  `EnclosingMethod`, nest/record/permitted-subclass attributes, and related
  structural attributes.
- Truncated attributes, oversized declared lengths, unconsumed in-attribute
  tails, and trailing class-file bytes.

**Code and control flow**

- `1 <= code_length <= 65535`, `max_stack`/`max_locals` policy limits.
- Complete instruction decoding, including `wide`, `tableswitch`, and
  `lookupswitch`, with switch alignment padding and 32-bit range overflow
  handling.
- Branch targets must be exact instruction starts for conditional branches,
  `goto`/`jsr`, `goto_w`/`jsr_w`, `ifnull`/`ifnonnull`, and both switch forms.
- `exception_table` range and boundary checks plus `catch_type` validation.
- Local-slot checks for every load/store, implicit local opcode, `iinc`, `ret`,
  and `wide` form; `long`/`double` accesses require two available slots.
- Bytecode constant-pool operands are type-checked for fields, invokes, `ldc`,
  type instructions, arrays, and dynamic call sites.

## Build and Test

The library and tests are compiled with `-std=c++17 -Wall -Wextra
-Wconversion -Werror` on Clang/GCC.

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

The test suite constructs class files in memory and covers:

- valid class parsing and branch/exception control flow;
- valid `tableswitch`, `lookupswitch`, and `wide` instructions;
- `Long`/`Double` reserved-slot overflow;
- constant-pool type mismatch and reference cycles;
- invalid Modified UTF-8;
- `goto` and switch targets inside instruction bytes;
- switch padding and range overflow;
- exception table `start_pc >= end_pc`;
- `max_locals` overflow for implicit, explicit, and `wide` local accesses;
- truncated instructions, attribute tails, and configurable stack/local limits.

The validator is a format and control-flow gate. It does not perform full JVM
type-state verification or replace the downstream sandbox. Keep `Code` size,
stack/local budgets, file size, and timeout policies tighter than the JVMS
absolute maxima where the plugin environment permits.
