# OTEZIP

A small ZIP library and command-line tool in C. The standard ZIP reader supports STORE and DEFLATE, verifies CRC-32 by default, and reads entry data in bounded chunks.

## Build and test

```sh
make
make -C test
make install
```

The integration tests use standard command-line archive tools and Python 3.
Run `make test-zip64-large` for full STORE and DEFLATE round trips with a file larger than 4 GiB. Allow at least 9 GiB of free temporary space on a filesystem that supports sparse files.

Run `python3 test/bench_read.py` on macOS or Linux to measure ZIP read throughput
with checksum verification, including a 10,000-entry archive, raw I/O, and
standalone CRC-32. Use `--baseline PATH` to compare another checkout and
`--libzip` to include a libzip installation found by `pkg-config`.

## Command line

```sh
./otezip -l archive.zip
./otezip -x archive.zip
./otezip -c archive.zip file1 file2 -z deflate
./otezip -a archive.zip file3 -z store
```

Appending to an existing ZIP requires space for a temporary copy of its entries beside the archive. OTEZIP replaces the archive after the update has been written and closed successfully. Append requires a single-link archive and a filesystem where the platform backend can retain its access controls. On Windows, files with filesystem encryption (EFS), alternate streams, or Dynamic Access Control metadata require a different update workflow.

Extraction skips existing destinations unless `-f` is set. Both modes publish files after reading and verifying their contents. `--no-verify-crc` permits checksum mismatches and prints a warning. `--ignore-zipbomb` relaxes output and expansion budgets for trusted input.

## Library

Add `src/include` to the include path and link `libotezip.a` (Make builds it in `out/default`), or use `otezip_dep` from Meson. Code written for the bare names `<zip.h>` and `<zlib.h>` can add `src/include/otezip` too, or use `otezip_compat_dep`; that path shadows the system zlib. The declarations have C linkage for C++ callers.

```c
#include <otezip/zip.h>

/* Open a read-only archive and stream entry zero. */
int error;
zip_t *archive = zip_open("archive.zip", ZIP_RDONLY, &error);
if (archive) {
    zip_file_t *entry = zip_fopen_index(archive, 0, 0);
    if (entry) {
        unsigned char buffer[65536];
        zip_int64_t count;
        while ((count = zip_fread(entry, buffer, sizeof(buffer))) > 0) {
            /* Consume count bytes. */
        }
        /* A negative count reports an I/O, decoding, or verification error. */
        zip_fclose(entry);
    }
    zip_close(archive);
}
```

Treat an entry as verified after its final successful read. Set extraction limits with `otezip_set_limits` before opening the first entry. Use `zip_open_from_source` for direct, read-only access to memory buffers. A successful open takes ownership of the source.

Use `otezip_source_file(fp)` to add or replace an entry from a seekable binary file. It reads from the beginning. Keep the file open until the operation returns, then close it yourself. A successful add or replacement consumes the source. On failure, call `zip_source_free`. STORE and DEFLATE process large inputs in chunks. Changing an existing large entry to either method with `zip_set_file_compression` needs temporary disk space for the uncompressed data.

Rebuild library clients when upgrading from the ZIP32 release. The layouts of `struct otezip_entry`, `zip_file_t` and `zip_source_t` have changed.

To select the compression method for new entries, call `otezip_set_default_method` before adding them. If the requested encoding does not reduce the entry size, the writer can fall back to STORE.

Changes to an existing archive, including `ZIP_TRUNCATE`, are staged beside it and replace it only when `zip_close` succeeds. As in libzip, a failed `zip_close` keeps the archive open: call `zip_discard` to drop the changes, which keeps the original file or removes a new one. Unlike libzip, closing a new archive without entries writes an empty ZIP.

## Format support

The default configuration reads and writes single-disk ZIP archives using STORE (method 0) and DEFLATE (method 8). It also extracts Apple LZFSE entries (method 99), including LZVN and both versions of LZFSE blocks. The reader supports data descriptors. Encrypted entries and data following the ZIP comment are unsupported.

OTEZIP reads, creates and appends single-disk ZIP64 archives. The writer uses ZIP64 automatically above 65,535 entries or when a size or offset reaches `0xffffffff`. STORE and DEFLATE support individual files larger than 4 GiB. Other codecs retain the 2 GiB limit for compressed and uncompressed payloads.

The default extraction budget is 8 GiB of total output per archive handle, with a 1,000-fold expansion limit plus 1 MiB of slack per entry. The 64 MiB limit on entry metadata (including filenames) and 128 MiB central directory limit still apply.

Use `-z brotli` to write RFC 7932 Brotli streams with the fast one-pass encoder. OTEZIP assigns those streams private ZIP method `0x5242` and reads them by default. Other ZIP tools may lack support for this method. The Brotli codec is built in and requires no additional linked library.

Some older OTEZIP releases used private encodings under the names `zstd`, `lzma`, `brotli`, and `lzfse`. For archives from those releases, enable `--legacy-codecs` on the CLI or call `otezip_set_legacy_codecs` before opening entries. These private encodings do not provide standard ZIP-LZMA or ZIP-Zstandard compatibility.
Old `BROT` entries use method 97 and remain readable with this option. Library callers can select RFC 7932 Brotli with `OTEZIP_METHOD_BROTLI` and identify old entries with `OTEZIP_METHOD_LEGACY_BROTLI`.

## License

MIT / 0-BSD

The in-tree Apple LZFSE decoder is distributed under its [BSD 3-Clause license](src/lib/lzfse/LICENSE).

The in-tree Google Brotli subset is distributed under its [MIT license](src/lib/brotli/LICENSE).
