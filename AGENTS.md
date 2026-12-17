# Agent Instructions for the OTEZIP project

## Project Structure & Module Organization

- Source: `src/lib/otezip.c`, `src/main.c`, headers in `src/include/otezip/zip.h`, config in `src/include/otezip/config.h`.
- Algorithms: minimalistic, but fully functional implementations for every compression algorithm `src/lib/*.inc.c` (deflate, lzma, brotli, zstd, lzfse).
- Tests: integration script `test/test.sh` and unit tests in `test/unit/`. Sample assets in `test/` (e.g., `test.zip`, sample files).

## Build, Test, and Development Commands

- Build default binary: `make`
- Choose algorithms: override the `OTEZIP_ENABLE_*` defaults from `config.h`, e.g. `make O=out/nozstd CPPFLAGS=-DOTEZIP_ENABLE_ZSTD=0` (Meson: `-Dc_args=-DOTEZIP_ENABLE_ZSTD=0`)
- Feature builds: `make test-features` builds each switch off and a STORE-only build with `-Werror` and checks help, selection and method IDs
- Install/uninstall: `make install` / `make uninstall`
- Run tests: `make -C test` (builds unit tests, runs integration script)
- Sanitized tests: `make test2`. Each configuration builds into its own `out/<name>` directory (objects, `libotezip.a`, CLI, unit tests); pick one with `O=out/<name>`
- Quick usage examples:
  - Create: `./otezip -c out.zip file1 file2 -z deflate` (options may go before or after the files)
  - List: `./otezip -l out.zip`
  - Extract: `./otezip -x out.zip`

## Coding Style & Naming Conventions

- Language: C (C99). Aim for warning-free builds with `-Wall`/`-Wextra`.
- Indentation: tabs preferred (match existing files). Keep lines concise.
- File naming: core in `otezip.*`; algorithms as `name-*.inc.c`; tests as `test_*.c` and `test_*.sh`.
- Preprocessor: guard features with `#if OTEZIP_ENABLE_*` (never `#ifdef`: a switch may be 0) and reuse `OTEZIP_METHOD_*` IDs from `config.h`. Describe each ZIP method once, in the codec table in `otezip.c`.
- Linkage: codec and helper functions are `static`. A new public symbol needs its declaration in a public header, a reference in `test/consumer/client.c` and an entry in `test/public_symbols.txt`.

## Testing Guidelines
- Unit tests: add focused tests in `test/unit/` and register in `test/unit/Makefile`.
- Integration: extend `test/test.sh` for end-to-end flows (create, list, extract). For nonstandard ZIP methods (e.g., Brotli, written as method 0x5242; legacy archives used 97), prefer verifying with `otezip` extraction; `unzip` may not support them.
- Run locally with `make -C test`; ensure added tests are deterministic and cleanup temp dirs.

## Commit & Pull Request Guidelines
- Commits: short, imperative summaries (e.g., "Fix deflate edge case"). Group related changes and keep scope tight.
- PRs: include a clear description, rationale, and a brief list of changes. Link issues where applicable.
- Verification: show how you built and tested (commands/output), and note any algorithm flags changed.

## Releases
- Bump the version in `config.h` and in `meson.build` together; Meson refuses to configure when they differ.

## Configuration Tips
- Enable/disable algorithms with `-DOTEZIP_ENABLE_*=0|1` (defaults in `config.h`). Ensure fallbacks work (code auto-falls back to STORE when compression is ineffective).
