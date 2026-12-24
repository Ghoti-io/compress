# PPMd

PPMd for the Ghoti.io Compress library, by Dmitry Shkarin: prediction by partial matching. There are two methods, for the two variants archives use, and a stream of one is noise to the other:

| Method | Variant | Used by | Order |
|---|---|---|---|
| `"ppmd7"` | H, with LZMA's range coder | 7z, coder `03 04 01` | 2 to 64 |
| `"ppmd8"` | I revision 1, with a carryless range coder | ZIP method 98 | 2 to 16 |

Both are **raw** streams: the order and the memory size are not in them.

**References:** PKWARE APPNOTE section 5.10 for ZIP's two-byte header. The format itself has no specification beyond its public-domain implementations. One person read 7-Zip's public-domain C files and described the format in prose, with no code; the code here was written by another from that description alone and checked against 7-Zip's output.

## The format

A tree of contexts, each holding which symbols followed some string of up to `order` bytes and how often. A symbol is looked for in the longest context that matches, and an escape is coded for each context that does not hold it; the longer contexts then learn it. How likely an escape is comes from adaptive tables of its own.

The tree lives in one block of `memory_size` bytes. **When that fills up is part of the format**, so the allocator's free lists, the order they are used in and the joining of free blocks have to match the encoder's exactly. When there is no room, `ppmd7` forgets everything and starts again. `ppmd8` does that, or, with `cut_off`, removes the deepest contexts and goes on.

ZIP writes an end mark (an escape from every context). 7z does not allow one and records the size instead.

## Options

| Key | Type | Default | Description |
|---|---|---|---|
| `<m>.order` | uint64 | 6 / 8 | Bytes of context. |
| `<m>.memory_size` | uint64 | 16 MiB | From 2 KiB; to 4 GiB - 37 (`ppmd7`), 256 MiB (`ppmd8`). ZIP can record whole MiB only. |
| `ppmd7.uncompressed_size` | uint64 | unknown | Where the decoder stops, for a stream written without an end mark: with a size set, one that has a mark is refused. Unknown (`UINT64_MAX`) stops at the mark. |
| `ppmd7.end_mark` | bool | true | Whether the encoder writes an end mark; false for 7z. |
| `ppmd8.cut_off` | bool | false | ZIP's restoration method: 0 is false, 1 is true. Method 2 is not supported, here or in 7-Zip. |
| `limits.max_*` | | | Output (default 512 MiB), memory (the model, in either direction), expansion ratio (default 2900). |

## Behaviour

- **Memory.** Encoder and decoder each take `memory_size` at once. An archive says how much, so set `limits.max_memory_bytes` for archives you do not trust.
- **Streaming.** Both directions work a byte at a time with no buffering of the input, and the decoder never reads past the end of its stream. `gcomp_encoder_flush` is not supported: the format has no place for it.
- **No bound.** `gcomp_encode_bound()` is `GCOMP_ERR_UNSUPPORTED`; `gcomp_encode_alloc()` grows its buffer. Random data grows by a few percent.
- **Strictness.** Like 7-Zip, the decoder refuses a stream that does not end cleanly: the wrong size, a missing end mark, or a changed last byte.
- **Against 7-Zip 25.01.** With the same settings the encoder's stream is the same, byte for byte, and each reads the other's, on text, executables, noise, runs and mixed data, with the memory filling up hundreds of times.
