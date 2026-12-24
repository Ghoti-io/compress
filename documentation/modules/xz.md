# xz

xz for the Ghoti.io Compress library. The method name is `"xz"`, with an encoder and a decoder.

The format is the one `xz` and liblzma read and write. A file is one or more streams. A stream is a 12-byte header (the magic `FD 37 7A 58 5A 00`, two bytes of flags that name the integrity check, and their CRC-32), blocks, an index of the blocks, and a 12-byte footer. A block is a header naming a chain of filters that ends in LZMA2, the chain's output, zero padding to a multiple of four bytes, and a check of the uncompressed bytes. The index lists each block's size, so that a reader can find one without reading the ones before it.

`gcomp_detect()` recognises the six magic bytes. `gcomp_peek()` reads the stream header and reports whether the stream carries a check.

## Registration

xz is auto-registered with the default registry when the library loads. For a registry of your own, call `gcomp_method_xz_register()` from `<ghoti.io/compress/xz.h>`. It needs `"lzma2"`, `"delta"` and `"bcj"` registered in the same registry, because each block is built from them; creating an encoder or decoder without them fails with a message that says so.

## Options

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `xz.preset` | int64 | 6 | Encoder effort and dictionary, 0..9, as xz's presets. |
| `xz.dict_size` | uint64 | 0 | Dictionary in bytes; 0 takes the preset's. The stream names the next size up that xz can spell (2^n or 3 * 2^(n-1)). |
| `xz.lc`, `xz.lp`, `xz.pb` | int64 | 3, 0, 2 | Literal context bits, literal position bits and position bits, each 0..4; `lc + lp` at most 4, which is LZMA2's limit. |
| `xz.check` | string | `crc64` | The integrity check of each block: `none`, `crc32`, `crc64` or `sha256`. |
| `xz.block_size` | uint64 | 0 | Uncompressed bytes per block; 0 puts the whole stream in one. Smaller blocks cost ratio and let a reader decode one without the rest. |
| `xz.filters` | string | empty | Filters applied before LZMA2, comma separated, in the order they are applied when encoding: `delta`, `delta:N`, or `x86`, `powerpc`, `ia64`, `arm`, `armthumb`, `sparc`, `arm64`, `riscv`, each with an optional `:OFFSET`. At most three. |
| `xz.concat` | bool | true | Decoder: read every stream in the input and the zero padding between them, as `xz -d` does. Set false to stop after the first stream's footer, for a container (zip's data descriptor) whose own bytes follow. The footer is read exactly, so nothing past it is taken and `gcomp_decoder_unconsumed()` reports nothing. |
| `threads.count` | uint64 | 1 | Worker threads. The encoder uses them only when `xz.block_size` is set; the decoder uses them to decode a stream of several blocks, unless `limits.max_memory_bytes` is set. The output never depends on the count. |
| `limits.max_output_bytes` | uint64 | 512 MiB | Maximum decompressed output. |
| `limits.max_memory_bytes` | uint64 | 0 (unlimited) | Maximum working memory. For the decoder, its windows and the list of blocks. For the encoder, the dictionary and match finder, the filters, the list of blocks and, with threads, the workers and their blocks; one that does not fit is refused at creation with `GCOMP_ERR_LIMIT`. |
| `limits.max_expansion_ratio` | uint64 | 8192 | Maximum output/input ratio, which is LZMA2's own ceiling. |
| `limits.max_window_bytes` | uint64 | 1.5 GiB | The largest dictionary a block may name. |

Unknown keys, an unknown check or filter name, and a number out of range are refused when the encoder or decoder is created.

## What the decoder does

**Everything the container says twice is compared.** The stream header's CRC; the block header's CRC; the sizes a block header may declare against what was read; the check against the decoded bytes; the index against the blocks that were actually read; the index's CRC; the footer's CRC; its backward size against the index that was read; its stream flags against the header's. Zero padding must be zero. A reader that checks one copy and trusts the other can be steered by a file with two different answers.

**Streams may follow one another**, with zero padding in multiples of four bytes between them, and are read as one, as `xz -d` does. A stream's check may differ from the next one's. Anything else after a stream, including padding that is not a multiple of four, is an error.

**The window is the one the header names.** The block's LZMA2 stage is given the block's dictionary as its window, so a match that reaches farther back than the header said is corrupt, as in liblzma. A header that names a dictionary over `limits.max_window_bytes` is refused with `GCOMP_ERR_LIMIT`, before anything is allocated for it.

**Unsupported things are refused, not skipped.** The format reserves twelve more integrity checks than the four implemented, and a stream that names one is `GCOMP_ERR_UNSUPPORTED` rather than decoded without its check: a caller who asked for a stream to be verified cannot be told it was not. The same goes for an unknown filter, a flag bit the format has not defined.

**Threads decode blocks.** With `threads.count` above one and `limits.max_memory_bytes` unset, the decoder reads the container on the calling thread and has workers decode the blocks. Where a block's LZMA2 data ends is found without decoding it, from the chunk headers (each says how many bytes it holds and how many it makes); the bytes are copied to a job and decoded into a buffer of exactly the size the chunks add up to, and finished blocks go to the caller in order. Every check a single thread makes is made, and an error is reported after the output of every block before it: a container error found while blocks are still out is held until they are in. What differs: a block that fails, and a stream cut off inside a block, deliver none of that block's output where one thread would have delivered some; a block is held whole in memory, compressed and decoded, so memory is about the blocks in flight, which is why a memory limit turns threads off; a block that would decode to more than 1 GiB is refused with `GCOMP_ERR_LIMIT` under threads. The room for a block is made before it is decoded, so the size its chunk headers claim is held to `limits.max_expansion_ratio` first, and no room is made past `limits.max_output_bytes`. `gcomp_decode_buffer()` with threads tries the cheaper route first: it reads the index at the end, hands each worker a stream of just its block, and runs the ordinary decoder on it; anything that route cannot take is left to the streaming decoder.

**Truncation is an error at `finish()`**, whatever the point: inside a header, a block, the index, or between the last block and the index.

## What the encoder does

**Blocks.** Input goes into the open block's chain until the block is full (`xz.block_size`) or the stream ends. A block is closed by finishing the chain, which leaves its compressed size known; then the padding and the check go out, and the block's two sizes are kept for the index. The block header does not carry the sizes, which the format allows: the encoder cannot go back to write them, and the index is where they are. An empty input writes a stream with no blocks, 32 bytes, as xz does.

**Blocks are independent.** Each starts a fresh LZMA2 stream with a fresh dictionary and fresh filter state, so a block's output depends only on its bytes. The stream depends on the bytes and the options, and not on how `update()` cut the input or how large the output buffers were.

**The chain.** A block's filters and LZMA2 are the methods of those names (`delta`, `bcj`, `lzma2`), run one into the next through a small buffer between each pair. With no filter the block is LZMA2 alone and nothing is copied extra.

**Flush.** A sync flush (`GCOMP_FLUSH_SYNC`) makes everything given so far available at the output and keeps the block open: the dictionary and the delta filter's state go on, so what follows still matches what came before, and a reader that has only the bytes written so far decodes all the input so far. (An LZMA2 chunk ends where the flush is.) A full flush (`GCOMP_FLUSH_FULL`) means forgetting everything before this point, which is what a block is, so it ends the block and what follows starts a new one; the stream is not ended either way. Two cases end the block on a sync flush too: a branch converter in front of LZMA2, which holds back bytes that may start a branch and cannot be flushed, and `threads.count` above one with a block size, where blocks are coded whole by workers. In both the stream decodes the same and is a little larger, and with threads the bytes for a stream that is sync-flushed differ from one thread's (a stream that is not flushed, or only full-flushed, does not).

**Threads.** With `threads.count` above one and `xz.block_size` set, blocks are coded by workers. The stream is the same bytes at any thread count, because each worker codes its block as a stream of one block through the same options and the block is cut out of it; so `threads.count` is a speed setting and nothing else. With no block size there is one block and nothing to share out, so threads do nothing: set `xz.block_size` to choose how much ratio to give up for speed, since a block cannot match across its edge. A block in flight holds its input and its coded stream, about twice the block size, and each worker is a whole encoder, dictionary and match finder included; `limits.max_memory_bytes` lowers the number of workers to what fits, and too small a limit to hold two keeps the encoder in line. A full flush closes the open block as it does without threads; a sync flush does too, which one thread's does not (see Flush).

**Bound.** The input, 6 bytes for each 16 KiB, and about 150 bytes for each block, plus 44 for the two ends and the index. A real stream is a few bytes over the input at worst.

## Tests

`tests/methods/xz/test_xz.cpp` checks both directions against liblzma, which it loads at run time, and is in `ORACLE_TEST_NAMES`; `Xz.LiblzmaIsActuallyAvailable` fails rather than skips when liblzma is missing. Streams are read from liblzma at every check and several presets, in several blocks (the threaded encoder cuts them), through filter chains, concatenated and padded. Streams written here are read by liblzma, whose decoder verifies the checks and the index.

The refusals are checked the same way: a valid stream with three blocks, a filter and a SHA-256 check is changed one byte at a time, three ways, and the two decoders must agree on every change about whether the result is still a stream; every proper prefix must be refused by both. A differential on valid input alone cannot see the error paths, which are most of a container's code.

`fuzz/fuzz_xz_decoder.c`, `fuzz_xz_encoder.c` and `fuzz_xz_roundtrip.c` fuzz the container; the encoder and round trip take their settings (preset, check, filters, block size) from the first two bytes of the input.
