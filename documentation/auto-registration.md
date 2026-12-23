# Auto-registration

The Ghoti.io Compress library supports automatic registration of compression methods with the default registry. When the library is loaded (before `main()` executes), built-in methods like `deflate` are automatically registered and ready to use.

## Overview

Auto-registration eliminates the need for explicit initialization code in most applications:

```c
// Without auto-registration (explicit):
gcomp_method_deflate_register(gcomp_registry_default());

gcomp_encoder_t *enc = NULL;
gcomp_encoder_create(gcomp_registry_default(), "deflate", NULL, &enc);

// With auto-registration (automatic):
// deflate is already registered when library loads
gcomp_encoder_t *enc = NULL;
gcomp_encoder_create(gcomp_registry_default(), "deflate", NULL, &enc);
```

## How It Works

Auto-registration uses platform-specific mechanisms to run initialization code at library load time:

| Platform | Mechanism |
|----------|-----------|
| GCC/Clang | `__attribute__((constructor))` |
| MSVC | `.CRT$XCU` section (C runtime startup) |
| MinGW | `__attribute__((constructor))` |

On other compilers nothing is registered automatically, and methods must be registered explicitly.

## Choosing the Methods Yourself

Whether the methods register themselves was settled when the library was built. Nothing a program defines before including a header can change it, and the default registry has no way to take a method out again.

A program that wants to say exactly which methods can be reached makes a registry of its own (see [Custom Registries](#custom-registries)) and passes that one to every call. A registry it made holds only what it registered, whatever the default registry holds. Passing `NULL` means the default registry.

### Building the library without auto-registration

`GCOMP_NO_AUTOREG` is an option of the library's own build:

```bash
make EXTRA_CFLAGS=-DGCOMP_NO_AUTOREG
```

The default registry of such a library starts empty, for every program that uses it. Each program then registers what it needs before its first call, and the calls are the same as with an ordinary library:

```c
gcomp_method_deflate_register(gcomp_registry_default());
```

The library's own tests expect the methods to be registered, so they do not pass in such a build.

A program that has to work with either kind makes the same call: where the method is already there, it does nothing and returns `GCOMP_OK`. To ask instead, look for the method:

```c
if (!gcomp_registry_find(gcomp_registry_default(), "deflate")) {
    // not registered
}
```

## Auto-Registered Methods

The following methods are auto-registered by default:

| Method | Header | Registration Function |
|--------|--------|----------------------|
| `bcj` | `<ghoti.io/compress/filter.h>` | `gcomp_method_bcj_register()` |
| `brotli` | `<ghoti.io/compress/brotli.h>` | `gcomp_method_brotli_register()` |
| `bzip2` | `<ghoti.io/compress/bzip2.h>` | `gcomp_method_bzip2_register()` |
| `deflate` | `<ghoti.io/compress/deflate.h>` | `gcomp_method_deflate_register()` |
| `deflate64` | `<ghoti.io/compress/deflate64.h>` | `gcomp_method_deflate64_register()` |
| `delta` | `<ghoti.io/compress/filter.h>` | `gcomp_method_delta_register()` |
| `gzip` | `<ghoti.io/compress/gzip.h>` | `gcomp_method_gzip_register()` |
| `implode` | `<ghoti.io/compress/implode.h>` | `gcomp_method_implode_register()` |
| `lz4` | `<ghoti.io/compress/lz4.h>` | `gcomp_method_lz4_register()` |
| `lzma` | `<ghoti.io/compress/lzma.h>` | `gcomp_method_lzma_register()` |
| `lzma2` | `<ghoti.io/compress/lzma.h>` | `gcomp_method_lzma2_register()` |
| `lzw` | `<ghoti.io/compress/lzw.h>` | `gcomp_method_lzw_register()` |
| `ppmd7` | `<ghoti.io/compress/ppmd.h>` | `gcomp_method_ppmd7_register()` |
| `ppmd8` | `<ghoti.io/compress/ppmd.h>` | `gcomp_method_ppmd8_register()` |
| `reduce` | `<ghoti.io/compress/reduce.h>` | `gcomp_method_reduce_register()` |
| `rle` | `<ghoti.io/compress/rle.h>` | `gcomp_method_rle_register()` |
| `shrink` | `<ghoti.io/compress/shrink.h>` | `gcomp_method_shrink_register()` |
| `xz` | `<ghoti.io/compress/xz.h>` | `gcomp_method_xz_register()` |
| `zlib` | `<ghoti.io/compress/zlib.h>` | `gcomp_method_zlib_register()` |
| `zstd` | `<ghoti.io/compress/zstd.h>` | `gcomp_method_zstd_register()` |

## Custom Registries

Auto-registration only affects the **default registry** (returned by `gcomp_registry_default()`). Custom registries created with `gcomp_registry_create()` are always empty and require explicit registration:

```c
gcomp_registry_t *custom = NULL;
gcomp_registry_create(NULL, &custom);

// Custom registry is empty; must register explicitly
gcomp_method_deflate_register(custom);

// Now deflate is available in the custom registry
gcomp_encoder_t *enc = NULL;
gcomp_encoder_create(custom, "deflate", NULL, &enc);

gcomp_registry_destroy(custom);
```

## Thread Safety

Auto-registration runs before `main()` in a single-threaded context, so no synchronization is needed during registration. The default registry can be safely accessed from multiple threads after initialization.

## Error Handling

Auto-registration errors are silently ignored. If registration fails (e.g., due to memory allocation failure), the method will not be available. Use explicit registration with error checking for critical applications:

```c
gcomp_status_t status = gcomp_method_deflate_register(gcomp_registry_default());
if (status != GCOMP_OK) {
    fprintf(stderr, "Failed to register deflate: %s\n",
            gcomp_status_to_string(status));
    return 1;
}
```

Note that explicit registration is idempotent—calling it when the method is already registered (via auto-registration or a previous explicit call) succeeds and returns `GCOMP_OK`.

## Adding Auto-Registration to New Methods

Method implementers can opt-in to auto-registration using the `GCOMP_AUTOREG_METHOD` macro:

```c
#include "autoreg/autoreg_platform.h"

// Method registration function
gcomp_status_t gcomp_method_mymethod_register(gcomp_registry_t *registry) {
    if (!registry) return GCOMP_ERR_INVALID_ARG;
    return gcomp_registry_register(registry, &g_mymethod);
}

// Enable auto-registration with the default registry
GCOMP_AUTOREG_METHOD(mymethod, gcomp_method_mymethod_register)
```

The macro parameters are:

1. **method_name**: A unique identifier (used to generate internal function names)
2. **register_fn**: The registration function to call

See `src/methods/deflate/deflate_register.c` for a complete example.
