# Partial reads

A compressed stream is read from the beginning. To get the byte at offset
900 MB you decode the 900 MB in front of it, because a back-reference may point
anywhere behind. That is what makes a compressed log, archive or column store
awkward to sample.

The way out is to write the file as several independent frames and record where
they are. `gcomp_seekable_*` does both halves.

```c
#include <ghoti.io/compress/seekable.h>
```

## Reading

```c
gcomp_seekable_t *s = NULL;
gcomp_seekable_open_buffer(NULL, "zstd", NULL, data, size, &s);

unsigned char window[4096];
size_t got = 0;
gcomp_seekable_read(s, 900ull * 1024 * 1024, window, sizeof(window), &got);

gcomp_seekable_close(s);
```

The buffer must outlive the handle: the index points into it and reads decode
straight out of it, so nothing is copied.

A read past the end is a short read, not an error — `got` says how much there
was.

| Function | |
|----------|-|
| `gcomp_seekable_open_buffer()` | Index a file that is already in memory |
| `gcomp_seekable_open_cb()` | Index a file through a read callback |
| `gcomp_seekable_size()` | Total decompressed size |
| `gcomp_seekable_frame_count()` | How many frames — the granularity of a seek |
| `gcomp_seekable_has_table()` | Did the file carry a seek table, or was one built by walking it? |
| `gcomp_seekable_read()` | Read a window at a decompressed offset |
| `gcomp_seekable_close()` | Done |

### From a file, or anything else

A file that is not in memory — and need not fit in it — is opened by handing
over a callback instead of a buffer. Nothing larger than one frame plus the
seek table is ever held.

```c
static gcomp_status_t file_read(void *ctx, uint64_t offset,
                                void *dst, size_t len, size_t *read_out) {
  FILE *fp = ctx;
  *read_out = 0;
  if (fseek(fp, (long)offset, SEEK_SET) != 0) return GCOMP_ERR_IO;
  size_t got = fread(dst, 1, len, fp);
  if (got == 0 && ferror(fp)) return GCOMP_ERR_IO;
  *read_out = got;              /* short is fine; it will ask again */
  return GCOMP_OK;
}

gcomp_seekable_t *s = NULL;
gcomp_seekable_open_cb(NULL, "zstd", NULL, file_read, fp, file_size, &s);
```

Reads are **not** sequential, so the source has to be able to go backwards:
opening reads the footer at the very end before anything else. `total_size` is
a parameter because a callback cannot be asked how long the file is.

The handle does not own `ctx` and `gcomp_seekable_close()` does not touch it.
Close the stream, then close the source.

What it costs, measured by `examples/seekable_file.c` on 8 MB of structured
data written with 256 KB frames — a 12,305-byte file in 32 frames:

| | fetched |
|-|---------|
| opening (file has a seek table) | 401 bytes in 3 calls |
| reading 64 bytes from the middle | 372 bytes, 3.0% of the file |
| a second read inside that frame | 0 bytes |

Opening a file *without* a table is the expensive case on a remote source: the
index is built by walking every frame header, which fetches the whole file
through a fixed window even though nothing is decoded.
`gcomp_seekable_has_table()` says afterwards which happened.

## Writing

```c
gcomp_options_t *o = NULL;
gcomp_options_create(&o);
gcomp_options_set_uint64(o, "zstd.seekable_frame_size", 256 * 1024);

size_t bound = 0;
gcomp_seekable_write_bound(NULL, "zstd", o, input_size, &bound);

void *file = malloc(bound);
size_t written = 0;
gcomp_seekable_write_buffer(NULL, "zstd", o, input, input_size,
                            file, bound, &written);
```

| Option | Default | |
|--------|---------|-|
| `zstd.seekable_frame_size` | 1 MiB | Decompressed bytes per frame |
| `zstd.seekable_checksum` | true | Record each frame's checksum in the table |

`zstd.seekable_frame_size` is the trade. Smaller frames mean finer seeking and
slightly worse compression, because each frame starts with no history: on 4 MiB
of structured text, 256 KiB frames cost about 1.6% of the input against 0.9%
for 1 MiB frames.

### From a stream

`gcomp_seekable_write_buffer()` needs the whole input at once. `zstd.seekable`
on an encoder writes the same file from a stream — for a log being appended to,
a pipe, an upload — and produces **byte-identical** output to the buffer writer
for the same input and options.

```c
gcomp_options_set_bool(opts, "zstd.seekable", 1);
gcomp_options_set_uint64(opts, "zstd.seekable_frame_size", 1u << 20);

gcomp_encoder_t *enc = NULL;
gcomp_encoder_create(registry, "zstd", opts, &enc);
/* update() as usual; finish() appends the seek table */
```

Input is accumulated to `zstd.seekable_frame_size` before anything is encoded,
because a frame has to declare a size that is not known until the frame is
complete. So output lags input by up to one frame — that is the cost of the
header/table redundancy, not an implementation detail to be optimised away.

**`flush` ends the frame**, which is what makes the mode usable for a file
being appended to: flush after each record and a reader can seek to it. Both
flush modes do the same thing, because a file of independent frames has no
history for a sync flush to preserve. A flush with nothing buffered writes
nothing rather than an empty frame.

`gcomp_encoder_reset()` starts a new file; the previous stream's frames are
dropped rather than added to the next table.

Note that `gcomp_encoder_create()` requires a real registry — unlike
`gcomp_encode_buffer()`, it does not fall back to the default one. Pass
`gcomp_registry_default()` if that is what you want.

## The format, and what it costs you

The [Zstandard seekable
format](https://github.com/facebook/zstd/blob/dev/contrib/seekable_format/zstd_seekable_compression_format.md):
independent frames, then a skippable frame (RFC 8878 §3.1.2, magic
`0x184D2A5E`) holding per-frame compressed and decompressed sizes, and a
nine-byte footer ending in `0x8F92EAB1`.

It is a convention on top of Zstandard rather than a container of its own, and
the point is what it does **not** cost: a skippable frame is something every
Zstandard decoder already steps over, so a seekable file is an ordinary stream
to anything that does not know about the table. `zstd -d` reads it,
`gcomp_decode_buffer()` reads it, and so does any other decoder. Nothing has to
understand seeking to read the file.

Tests hold both ends of that: files libzstd writes are read here, and files
written here are read by libzstd's seekable reader *and* decompressed as plain
streams.

## Files nobody made seekable

A file with no seek table can still be opened, as long as every frame declares
its decompressed size in its own header (RFC 8878 §3.1.1.1.4). The index is
built by walking the compressed bytes — frame headers only, nothing decoded —
which makes any concatenated multi-frame file random-access for the cost of
reading its headers.

`gcomp_seekable_has_table()` says which happened. Both give the same answers.

A frame that declares no size cannot be placed without decoding everything
before it, so a file containing one is refused with `GCOMP_ERR_UNSUPPORTED`
rather than opened into a handle whose every read would decode the whole file.

## What is refused, and when

Everything that can be checked is checked at open, because that is the point at
which a broken file can still be reported as a broken file rather than as a
decode failure part way through somebody's read:

- A seek table whose frame sizes do not add up to the bytes in front of it —
  a truncated or edited file — is `GCOMP_ERR_CORRUPT`.
- A file without a table that ends part way through a frame, data or
  skippable, is `GCOMP_ERR_CORRUPT`. One cut exactly between two frames is a
  complete, shorter Zstandard stream, and nothing in it can say otherwise.
- A `Seek_Table_Descriptor` with reserved bits set is `GCOMP_ERR_CORRUPT`: a
  table whose shape this build does not know is one it would misread.
- A method other than `zstd` is `GCOMP_ERR_UNSUPPORTED`. LZ4's independent
  blocks can be decoded alone, but a compressed block's header does not say
  what it expands to, so an index cannot be built without decoding the file —
  which is the thing this exists to avoid.

## Not yet

`zstd.seekable` with `threads.count > 1`. Parallel mode already makes an
independent frame per job, but where the boundaries fall is decided by
`zstd.job_size`, so the file would not have the frames that were asked for.
Reconciling the two and building the table from job results in order is a
change to the parallel result path rather than a flag, so the combination is
refused rather than quietly producing something else.

## See also

- [Threading](../threading.md) — `threads.count` on decode, which uses the same
  frame boundaries
- [`examples/seekable_read.c`](../../examples/seekable_read.c) — from a buffer
- [`examples/seekable_file.c`](../../examples/seekable_file.c) — from a file,
  through a callback, with the fetch counts printed
