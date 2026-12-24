# Shrink

Shrinking for the Ghoti.io Compress library. The method name is `"shrink"`; it encodes and decodes a **raw** stream with no header, trailer or checksum: the container supplies those. It is ZIP method 1, the first method PKZIP had.

**References:** PKWARE APPNOTE section 5.1.

## The format

Lempel-Ziv-Welch with codes of 9 to 13 bits, read least significant bit first. Codes 0 to 255 are bytes; every code after the first makes an entry of the code before it and the first byte of its own string, at the lowest free code from 257. Code 256 is a control, followed by a code that says which:

| after 256 | meaning |
|---|---|
| 1 | the codes after it are one bit longer (the compressor, not the table, decides when) |
| 2 | free every entry that no other entry builds on; the freed codes are made again, lowest first |

There is no end marker: the stream ends where the input does, and the fewer than eight bits after the last code are padding. So the format alone cannot tell a stream cut at the end of a code from a whole one; a declared size can.

## Options

| Key | Type | Default | Description |
|---|---|---|---|
| `shrink.uncompressed_size` | uint64 | 0 | Where the decoder stops, as the container records it. A stream that ends before it is `GCOMP_ERR_CORRUPT`. A container's size should always be given; with 0 the decoder runs to the end of the input. |
| `limits.max_*` | | | Output (default 512 MiB), memory, expansion ratio (default 7282, the format's own ceiling: 8192 bytes in nine bits). |

## Behaviour

- **Decoder.** Resumable at any byte. A stream that stops in the middle of a code (eight or more bits left over, more than padding can be), between a 256 and its control, or short of `shrink.uncompressed_size` is `GCOMP_ERR_CORRUPT` at `finish`. Without a size, a stream cut where the leftover bits could be padding is accepted with the bytes decoded so far.
- **Encoder.** A dictionary of strings with a hash lookup. Within 64 codes of the end of the table it sends 256, 2 at a moment when the code it has just sent is a byte or has a child, since the entry made next is built on that code and a leaf would be freed from under it. It does not support `gcomp_encoder_flush`: the codes run on across bytes, so there is no place to stop.
- **Readers.** 7-Zip 25.01 reads everything this encoder writes. Info-ZIP unzip 6.00 reads it except after many partial clears, where it differs from the APPNOTE and from 7-Zip in a corner (seen from a few hundred kilobytes of mixed data); The Unarchiver 1.10.8 stops on larger streams. Real shrink members written by other programs, one of them filling the table and clearing it, all unpack here to the CRC-32 their headers record.
- **Real files.** Real members written by other programs (a table that fills and is cleared among them) are fetched by `tools/legacy_zip/fetch.sh` from other projects' test data, pinned by commit and SHA-256 and not committed; each unpacks to the CRC-32 its header records.
