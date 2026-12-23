# LZW

LZW compression and decompression for the Ghoti.io Compress library. The method name is `"lzw"` and supports stream encode and decode.

The library does not define a canonical container; stream interpretation is **profile-driven**. Two reference profiles are provided:

- **GIF LZW** (`"gif"`): LSB-first bit packing (GIF 89a style)
- **TIFF LZW** (`"tiff"`): MSB-first bit packing (TIFF 6.0 style)

PDF's LZWDecode filter is the TIFF profile with one parameter; see [PDF](#pdf).

**References:** GIF 89a (LZW image data), TIFF 6.0 (LZW compression), ISO 32000-1 7.4.4 (PDF LZWDecode).

## Registration

LZW is **auto-registered** with the default registry when the library loads:

```c
#include <ghoti.io/compress/compress.h>
#include <ghoti.io/compress/lzw.h>

// lzw is already available
gcomp_encoder_t *enc = NULL;
gcomp_encoder_create(gcomp_registry_default(), "lzw", NULL, &enc);
```

A registry of your own starts empty, so register the method there explicitly:

```c
gcomp_registry_t *custom = NULL;
gcomp_registry_create(NULL, &custom);
gcomp_method_lzw_register(custom);
```

See [Auto-Registration](../auto-registration.md) for details.

## Options

### LZW-specific options

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `lzw.format` | string | `"gif"` | Profile: `"gif"` (LSB) or `"tiff"` (MSB). Declared in the schema, so any other value is refused when the encoder or decoder is created. |
| `lzw.early_change` | bool | (format default) | Whether codes widen one dictionary entry early. If unset: no for `"gif"`, yes for `"tiff"`. Set it for a PDF stream whose `EarlyChange` is 0. |
| `lzw.lit_width` | uint64 | (format default) | Literal width in bits, 2 to 8. If unset: 8 for both formats |
| `lzw.max_code_bits` | uint64 | 12 | Maximum code width in bits, 9 to 12 (12 → 4096 entries). Declared in the schema, so it is refused at create rather than from inside the method. |
| `lzw.encoder_lookup` | string | `"hash"` | Encoder dictionary lookup: `"linear"` (O(n) scan) or `"hash"` (O(1), faster). Decoder is unchanged. Declared in the schema, so any other value is refused when the encoder or decoder is created. |

### Core limit options

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `limits.max_output_bytes` | uint64 | 512 MiB | Maximum decompressed output (decoder) |
| `limits.max_memory_bytes` | uint64 | 0 (unlimited) | Maximum working memory (encoder and decoder) |
| `limits.max_expansion_ratio` | uint64 | 2560 | Maximum output/input ratio (decoder). The default is the format's own ceiling: TIFF 6.0 §13 caps a code at twelve bits and the longest table entry at 3839 bytes. It was documented as 0 and *was* 0, because the decoder never initialised the field. |

Limits are enforced by the method; exceeding any limit returns `GCOMP_ERR_LIMIT`. Unknown option keys yield `GCOMP_ERR_INVALID_ARG` at create time (schema policy: `GCOMP_UNKNOWN_KEY_ERROR`).

### Memory limit enforcement

`limits.max_memory_bytes` is enforced at **init** (encoder and decoder creation). All dynamic allocations are tracked and checked after allocation; if total usage would exceed the limit, create fails with `GCOMP_ERR_LIMIT` and a detail string that includes current and maximum bytes.

**What is counted:** Encoder and decoder state structures, the dictionary tables (`prefix_code`, `append_char`), and (decoder only) the decode stack and the pending output buffer. When `lzw.encoder_lookup=hash`, the encoder also allocates a hash table (size proportional to capacity). All sizes scale with `lzw.max_code_bits`.

**Baseline (approximate) for default `lzw.max_code_bits=12` (capacity 4096):**

- **Encoder:** state + 4096×2 bytes (prefix_code) + 4096×1 byte (append_char) ≈ 12.5 KB; with `encoder_lookup=hash` add the hash table (proportional to capacity).
- **Decoder:** state + pending buffer (capacity = 2^max_code_bits) + 4096×2 (prefix_code) + 4096×1 (append_char) + 4096×1 (stack) ≈ 20.5 KB for default 12-bit capacity.

With smaller `lzw.max_code_bits` (e.g. 9 → capacity 512), baseline is proportionally smaller. Setting `limits.max_memory_bytes` below the required baseline causes create to fail with `GCOMP_ERR_LIMIT`.

## Format profiles

Both profiles share the same high-level LZW mechanics (dictionary growth, CLEAR reset, EOI termination), but differ in **bit packing order** and **code-width growth rule**.

### Shared semantics (both profiles)

- **Base dictionary:** codes 0–255 represent single-byte literals.
- **CLEAR code:** resets dictionary to literals-only and resets the current code width.
- **EOI code:** marks end-of-information; the decoder requires EOI to complete successfully. A stream that stops without one still delivers every byte it encodes: `gcomp_decoder_update()` succeeds, and only `gcomp_decoder_finish()` reports `GCOMP_ERR_CORRUPT`. `gcomp_decode_buffer()` returns that status with the bytes and their count filled in. A caller whose format tolerates a missing EOI can keep them.
- **Code widths:** variable-width codes from the initial width up to `lzw.max_code_bits` (default 12).
- **KwKwK case:** the decoder implements the standard KwKwK edge case (code equals next unassigned code).

The stream does **not** embed the format identifier; encoder and decoder must use the same `lzw.format` and `lzw.early_change`. A stream read with the wrong early change decodes correctly up to the first width step, about 254 codes in, and is garbage after it. That usually ends in `GCOMP_ERR_CORRUPT`, but nothing guarantees it, and a stream shorter than that reads the same either way.

### Streaming note

Code packing is bit-level. The encoder/decoder may retain partial-byte state between `update()` calls, so you can stream with arbitrarily sized buffers. The stream is byte-oriented externally (your buffers are bytes), but not necessarily byte-aligned internally.

### GIF (`lzw.format` = `"gif"`)

- **Bit order:** LSB-first (least-significant bit first within the byte stream).
- **Default literal width:** 8.
- **Initial code width:** 9 bits (literals + CLEAR + EOI).
- **Code-width increment rule:** increment when `next_code == 2^current_bits` (GIF rule).

### TIFF (`lzw.format` = `"tiff"`)

- **Bit order:** MSB-first (most-significant bit first within the byte stream).
- **Default literal width:** 8.
- **Initial code width:** 9 bits.
- **Code-width increment rule:** increment when `next_code == 2^current_bits - 1` (TIFF rule, the "early change").

### PDF

PDF's LZWDecode filter packs bits as TIFF does, and its `EarlyChange` parameter
says which of the two increment rules applies. It is 1 when the file does not
give it (ISO 32000-1, 7.4.4.3, Table 8). Pass it through:

```c
gcomp_options_set_string(opts, "lzw.format", "tiff");
gcomp_options_set_bool(opts, "lzw.early_change", early_change); // 1 or 0
```

The filter's `Predictor` parameters are not part of LZW and are the caller's to
undo.

## Error handling

### Error codes

| Code | Meaning |
|------|---------|
| `GCOMP_ERR_INVALID_ARG` | NULL registry/encoder/decoder; NULL buffer pointer with size > 0; unknown or invalid option |
| `GCOMP_ERR_LIMIT` | Output would exceed `max_output_bytes`; expansion ratio would exceed `max_expansion_ratio`; memory would exceed `max_memory_bytes` at init; output buffer too small |
| `GCOMP_ERR_CORRUPT` | Truncated stream, invalid code sequence, missing EOI, etc. |
| `GCOMP_ERR_MEMORY` | Failed to allocate encoder/decoder state |

### Error details

All error returns set detail via `gcomp_encoder_set_error()` / `gcomp_decoder_set_error()`. Use `gcomp_encoder_get_error_detail()` or `gcomp_decoder_get_error_detail()` after a failed call.

## Streaming usage

### Encoding

```c
gcomp_options_t *opts = NULL;
gcomp_options_create(&opts);
gcomp_options_set_string(opts, "lzw.format", "gif");

gcomp_encoder_t *enc = NULL;
gcomp_encoder_create(registry, "lzw", opts, &enc);

gcomp_buffer_t in_buf = { input_data, input_len, 0 };
gcomp_buffer_t out_buf = { output_array, output_capacity, 0 };

gcomp_encoder_update(enc, &in_buf, &out_buf);
gcomp_encoder_finish(enc, &out_buf);  // Emits EOI and flushes bit writer

size_t encoded_len = out_buf.used;
gcomp_encoder_destroy(enc);
gcomp_options_destroy(opts);
```

### Decoding

```c
gcomp_options_t *opts = NULL;
gcomp_options_create(&opts);
gcomp_options_set_string(opts, "lzw.format", "tiff");

// Optional: set limits for untrusted input
gcomp_options_set_uint64(opts, "limits.max_output_bytes", 10 * 1024 * 1024);
gcomp_options_set_uint64(opts, "limits.max_expansion_ratio", 100);

gcomp_decoder_t *dec = NULL;
gcomp_decoder_create(registry, "lzw", opts, &dec);

gcomp_buffer_t in_buf = { encoded_data, encoded_len, 0 };
gcomp_buffer_t out_buf = { output_array, output_capacity, 0 };

gcomp_decoder_update(dec, &in_buf, &out_buf);
gcomp_decoder_finish(dec, &out_buf);  // Requires EOI

gcomp_decoder_destroy(dec);
gcomp_options_destroy(opts);
```

## Flushing

`gcomp_encoder_flush()` emits every code for the input consumed so far. See
[Streaming API](../api/streaming.md#flushing) for the general contract.

Two things are specific to LZW, and both follow from it being a bare bit
stream:

**The flush emits a `CLEAR`.** Codes are 9–12 bits, so at any moment the last
code written is partly in the bit writer and partly in the bytes already handed
over — and a decoder cannot decode a code it only has part of. Writing one more
code pushes the previous one entirely into whole bytes, and `CLEAR` is the code
that means something harmless there. The format already uses it mid-stream when
the dictionary fills, so every decoder handles it.

**The flush is therefore always a full flush.** `CLEAR` resets the dictionary
and the code width; there is no way to push the pending code out without it, so
`GCOMP_FLUSH_SYNC` and `GCOMP_FLUSH_FULL` produce identical bytes.

**The output is not byte-aligned.** Padding to a byte boundary would put bits
into the stream that the decoder would read as the start of the next code, so
the partial byte stays in the encoder and continues into the next output
window. The data promise holds; the byte-boundary one does not. GIF and TIFF
get aligned boundaries from sub-block and strip lengths *outside* the LZW
stream, and a caller who needs them needs a framed format too.

## Reset

Encoder and decoder support `gcomp_encoder_reset()` and `gcomp_decoder_reset()`. Reset clears dictionary state and partial bit state; options are retained. Use reset to reuse the same instance for another stream without destroy/create.

## Security considerations

- For untrusted encoded input, set `limits.max_output_bytes` and `limits.max_expansion_ratio` to avoid decompression bombs.
- Buffer pointer validation: `update()` and `finish()` return `GCOMP_ERR_INVALID_ARG` if `input->data` or `output->data` is NULL when the corresponding size is greater than zero.

## See also

- [Streaming API](../api/streaming.md) - General streaming usage patterns
- [Limits](../api/limits.md) - Safety limit configuration
- [Errors](../api/errors.md) - Error handling patterns
- [Auto-Registration](../auto-registration.md) - How methods are registered

