# OTEZIP

A small ZIP library and command-line tool in C. The standard ZIP reader supports STORE and DEFLATE, verifies CRC-32 by default, and reads entry data in bounded chunks.

## Build and test

```sh
make
make -C test
make install
```

The integration tests use standard command-line archive tools and Python 3.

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

Extraction skips existing destinations unless `-f` is set. Both modes publish files after reading and verifying their contents. `--no-verify-crc` permits checksum mismatches and prints a warning. `--ignore-zipbomb` relaxes output and expansion budgets for trusted input.

## Library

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

To select the compression method for new entries, call `otezip_set_default_method` before adding them. If the requested encoding does not reduce the entry size, the writer can fall back to STORE.

## Format support

The default configuration reads and writes single-disk ZIP32 archives using STORE (method 0) and DEFLATE (method 8). It also extracts Apple LZFSE entries (method 99), including LZVN and both versions of LZFSE blocks. The reader supports data descriptors. Encrypted entries, ZIP64 records, and data following the ZIP comment are unsupported.

Some older OTEZIP releases used private encodings under the names `zstd`, `lzma`, `brotli`, and `lzfse`. For archives from those releases, enable `--legacy-codecs` on the CLI or call `otezip_set_legacy_codecs` before opening entries. These private encodings do not provide standard ZIP-LZMA or ZIP-Zstandard compatibility.

## License

MIT / 0-BSD

The in-tree Apple LZFSE decoder is distributed under its [BSD 3-Clause license](src/lib/lzfse/LICENSE).
