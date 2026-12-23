# Ghoti.io Compress

Compress and decompress data from C: gzip, zstd, LZ4, Brotli, xz, bzip2 and
more, all through the same few functions. Hand it a whole buffer, or feed it a
stream a piece at a time.

It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite). Every format is
implemented here, so there is no zlib or liblzma to install. To open a ZIP, tar
or 7z file, see [Ghoti.io Archive](https://github.com/Ghoti-io/archive).

**Contents:** [A first look](#a-first-look) · [Get it](#get-it) · [Which method?](#which-method) · [What's in the box](#whats-in-the-box) · [More examples](#more-examples) · [Good to know](#good-to-know) · [Learn more](#learn-more) · [Platforms](#platforms-and-status) · [Working on Compress](#working-on-compress)

## A first look

This program, `show.c`, compresses a string and gets it back:

```c
#include <ghoti.io/compress/compress.h>
#include <stdio.h>
#include <string.h>

int main(void) {
  char text[1000] = "";
  while (strlen(text) + strlen("row, row, row your boat\n") < sizeof(text)) {
    strcat(text, "row, row, row your boat\n");
  }

  // The first NULL is the usual set of methods, the second the usual options.
  void * packed = NULL;
  size_t packed_size = 0;
  gcomp_status_t status = gcomp_encode_alloc(NULL, "zstd", NULL, text,
      strlen(text), &packed, &packed_size);

  void * plain = NULL;
  size_t plain_size = 0;
  if (status == GCOMP_OK) {
    status = gcomp_decode_alloc(NULL, "zstd", NULL, packed, packed_size,
        &plain, &plain_size);
  }

  if (status == GCOMP_OK) {
    printf("%zu bytes became %zu, and %zu again\n", strlen(text), packed_size,
        plain_size);
  }
  else {
    fprintf(stderr, "%s\n", gcomp_status_to_string(status));
  }

  gcomp_buffer_free(NULL, plain);
  gcomp_buffer_free(NULL, packed);
  return status == GCOMP_OK ? 0 : 1;
}
```

It prints `984 bytes became 35, and 984 again`.

To use another format, change `"zstd"`.

## Get it

Compress comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o show show.c $(pkg-config --cflags --libs ghoti.io-compress-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

## Which method?

You choose a method by its name. All of them compress and decompress.

| Name | Good for | Guide |
| --- | --- | --- |
| `"zstd"` | A good first choice: fast, with small results | [zstd](documentation/modules/zstd.md) |
| `"lz4"` | Speed above all | [lz4](documentation/modules/lz4.md) |
| `"gzip"` | `.gz` files, and anything that must open everywhere | [gzip](documentation/modules/gzip.md) |
| `"zlib"`, `"deflate"` | The same compression inside other formats, such as PNG and ZIP | [zlib](documentation/modules/zlib.md), [deflate](documentation/modules/deflate.md) |
| `"brotli"` | Web content | [brotli](documentation/modules/brotli.md) |
| `"xz"`, `"lzma"`, `"lzma2"` | Small files, when time matters less | [xz](documentation/modules/xz.md), [lzma](documentation/modules/lzma.md) |
| `"bzip2"` | `.bz2` files | [bzip2](documentation/modules/bzip2.md) |
| `"ppmd7"`, `"ppmd8"` | Small results on text; slow, and heavy on memory | [ppmd](documentation/modules/ppmd.md) |
| `"lzw"`, `"rle"` | Older formats, such as GIF and TIFF | [lzw](documentation/modules/lzw.md), [rle](documentation/modules/rle.md) |

A few more are here for reading ZIP and 7z archives:
[`"deflate64"`](documentation/modules/deflate64.md),
[`"shrink"`](documentation/modules/shrink.md),
[`"reduce"`](documentation/modules/reduce.md) and
[`"implode"`](documentation/modules/implode.md).
[`"delta"` and `"bcj"`](documentation/modules/filters.md) do not make data
smaller; they rearrange it so that another method can do better.

## What's in the box

[`compress.h`](include/ghoti.io/compress/compress.h) has the functions for whole
buffers.

| I want to... | Header | Start with |
| --- | --- | --- |
| Compress or decompress a buffer | [`compress.h`](include/ghoti.io/compress/compress.h) | `gcomp_encode_alloc()`, `gcomp_decode_alloc()` |
| Do the same into memory I supply | [`compress.h`](include/ghoti.io/compress/compress.h) | `gcomp_encode_bound()`, `gcomp_encode_buffer()`, `gcomp_decode_buffer()` |
| Find out how a file was compressed | [`compress.h`](include/ghoti.io/compress/compress.h) | `gcomp_detect()` |
| Compress a file, a socket or any other stream | [`stream.h`](include/ghoti.io/compress/stream.h) | `gcomp_encode_stream_cb()`, `gcomp_decode_stream_cb()` |
| Feed in data as it arrives | [`stream.h`](include/ghoti.io/compress/stream.h) | `gcomp_encoder_create()`, `gcomp_decoder_create()` |
| Set the level, threads or a safety limit | [`options.h`](include/ghoti.io/compress/options.h) | `gcomp_options_create()` |
| Read from the middle of a compressed file | [`seekable.h`](include/ghoti.io/compress/seekable.h) | `gcomp_seekable_open_buffer()` |
| Compress many small, similar messages | [`dict.h`](include/ghoti.io/compress/dict.h) | `gcomp_dict_train()` |
| Compute a checksum | [`crc32.h`](include/ghoti.io/compress/crc32.h), [`adler32.h`](include/ghoti.io/compress/adler32.h), [`xxhash32.h`](include/ghoti.io/compress/xxhash32.h), [`xxhash64.h`](include/ghoti.io/compress/xxhash64.h) | `gcomp_crc32()` |

## More examples

### Compress a stream

This is a small `gzip`: it reads standard input and writes standard output,
using little memory however long the input is.

```c
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/stream.h>
#include <stdio.h>

static gcomp_status_t read_file(void * ctx, uint8_t * dst, size_t cap,
    size_t * out_n) {
  *out_n = fread(dst, 1, cap, ctx);  // Reading 0 bytes means the end.
  return ferror((FILE *)ctx) ? GCOMP_ERR_IO : GCOMP_OK;
}

static gcomp_status_t write_file(void * ctx, const uint8_t * src, size_t n,
    size_t * out_n) {
  *out_n = fwrite(src, 1, n, ctx);
  return *out_n == n ? GCOMP_OK : GCOMP_ERR_IO;
}

int main(void) {
  gcomp_status_t status = gcomp_encode_stream_cb(NULL, "gzip", NULL,
      read_file, stdin, write_file, stdout);
  if (status != GCOMP_OK) {
    fprintf(stderr, "%s\n", gcomp_status_to_string(status));
    return 1;
  }
  return 0;
}
```

### Set options

Options have names, and each method's guide lists its own.

```c
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/options.h>
#include <stdio.h>

int main(void) {
  static char data[1000000];  // A megabyte of zeros.
  void * packed = NULL;
  size_t packed_size = 0;

  gcomp_options_t * options = NULL;
  gcomp_status_t status = gcomp_options_create(&options);
  if (status == GCOMP_OK) {
    status = gcomp_options_set_int64(options, "zstd.level", 10);
  }
  if (status == GCOMP_OK) {
    status = gcomp_options_set_uint64(options, "threads.count", 4);
  }
  if (status == GCOMP_OK) {
    status = gcomp_encode_alloc(NULL, "zstd", options, data, sizeof(data),
        &packed, &packed_size);
  }

  printf("%s\n", gcomp_status_to_string(status));
  gcomp_buffer_free(NULL, packed);
  gcomp_options_destroy(options);
  return status == GCOMP_OK ? 0 : 1;
}
```

There are more programs in [`examples/`](examples).

## Good to know

- **Set a size limit for input you don't trust.** A tiny file can expand to an
  enormous one. `gcomp_decode_alloc()` stops at 512 MiB unless you set
  `limits.max_output_bytes`. When you decode a stream, set that option yourself:
  some methods have the same default, but Brotli, bzip2, xz, LZMA and PPMd have
  none.
- **`GCOMP_ERR_LIMIT` often means "more room, please".** When you supply the
  output buffer, it says the buffer is full. In a stream, call again with more
  room and carry on.
- **A misspelled option is an error,** except in `"gzip"` and `"zlib"`, which
  ignore names they don't know.
- **`.gz` files can hold several parts.** Only the first is read unless you set
  `gzip.concat` to true.
- **Not every format can be recognized.** `gcomp_detect()` knows zstd, LZ4, gzip,
  bzip2 and xz, and makes a good guess at zlib. The others have no marker at the
  start, so you must know what you have.
- **One thread for each encoder or decoder.** The methods are set up before
  `main()` runs, and any thread can use them.
- **Free what `..._alloc()` gives you** with `gcomp_buffer_free()`, not `free()`.

## Learn more

- **Using it:** [streaming](documentation/api/streaming.md),
  [errors](documentation/api/errors.md),
  [safety limits](documentation/api/limits.md),
  [dictionaries](documentation/api/dictionaries.md),
  [reading from the middle](documentation/api/seekable.md),
  [threads](documentation/threading.md)
- **When something goes wrong:** [troubleshooting](documentation/troubleshooting.md)
- **How it is built:** [architecture](documentation/architecture.md),
  [building](documentation/building.md),
  [testing](documentation/testing/testing.md)

For the full reference, run `make docs` and open `docs/html/index.html`.

## Platforms and status

Compress has not had its first release, so its API can still change.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested with every change |
| Windows | Has run on Windows 11, built with MinGW; tested less often than Linux. Newer methods have not been run there |
| macOS | Has build support, but no confirmed test results |

## Working on Compress

Compress needs [CUtil](https://github.com/Ghoti-io/cutil), for memory and
threads, and [Security](https://github.com/Ghoti-io/security), for the SHA-256
check in xz files. The suite installs them for you. The tests also need
[GoogleTest](https://github.com/google/googletest), and the fuzzers need AFL++.

From the directory that holds `suite/` and `libs/`, after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
make -C libs/compress test PREFIX="$PWD/.local"
```

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests |
| `make test-asan` | Runs them with memory and undefined-behavior checks |
| `make test-tsan` | Runs them with a data-race checker |
| `make check-oracle` | Compares results with the original tools (needs containers; run `make oracle-build` first) |
| `make bench` | Builds the speed tests |
| `make fuzz-help` | Explains how to run the fuzzers |
| `make help` | Lists everything else |

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
