/* config.h - Configuration options for otezip */

#ifndef OTEZIP_CONFIG_H
#define OTEZIP_CONFIG_H

/* The one release version. meson.build checks its own against this. */
#define OTEZIP_VERSION_MAJOR 0
#define OTEZIP_VERSION_MINOR 6
#define OTEZIP_VERSION_PATCH 2

#define OTEZIP_STRINGIFY(x) #x
#define OTEZIP_TOSTRING(x) OTEZIP_STRINGIFY(x)

#define OTEZIP_VERSION OTEZIP_TOSTRING(OTEZIP_VERSION_MAJOR) "." OTEZIP_TOSTRING(OTEZIP_VERSION_MINOR) "." OTEZIP_TOSTRING(OTEZIP_VERSION_PATCH)

/* Compression algorithm selection: 1 builds a ZIP method in, 0 leaves it
 * out. Each default can be overridden from the command line, for example
 *   make CPPFLAGS=-DOTEZIP_ENABLE_ZSTD=0
 *   meson setup build -Dc_args=-DOTEZIP_ENABLE_ZSTD=0
 * These switches select ZIP entry methods only. The zlib-compatible API
 * (otezip_deflate, otezip_inflate and their aliases) and the CLI's gzip
 * modes are always built, so OTEZIP_ENABLE_DEFLATE=0 removes DEFLATE as a
 * ZIP method but keeps them. */
#ifndef OTEZIP_ENABLE_DEFLATE
#define OTEZIP_ENABLE_DEFLATE 1
#endif
/* RFC 7932 Brotli entries (method 0x5242), and reading legacy method 97 */
#ifndef OTEZIP_ENABLE_BROTLI
#define OTEZIP_ENABLE_BROTLI 1
#endif
/* Reading Apple LZFSE (method 99), and legacy private LZFSE (method 100) */
#ifndef OTEZIP_ENABLE_LZFSE
#define OTEZIP_ENABLE_LZFSE 1
#endif
/* Private formats of older OTEZIP releases (see otezip_set_legacy_codecs) */
#ifndef OTEZIP_ENABLE_ZSTD
#define OTEZIP_ENABLE_ZSTD 1
#endif
#ifndef OTEZIP_ENABLE_LZMA
#define OTEZIP_ENABLE_LZMA 1
#endif

/* STORE is always available: it is the fallback for every other method */
#ifndef OTEZIP_ENABLE_STORE
#define OTEZIP_ENABLE_STORE 1
#endif
#if !OTEZIP_ENABLE_STORE
#error "OTEZIP_ENABLE_STORE=0 is not supported: STORE is the fallback method"
#endif

// ---------------------------------------------- //

// Compression algorithm ID numbers (from ZIP spec)
// ** DO NOT CHANGE - these are standard values **
#define OTEZIP_METHOD_STORE    0
#define OTEZIP_METHOD_DEFLATE  8
#define OTEZIP_METHOD_LZMA    14
#define OTEZIP_METHOD_ZSTD    93
/* Brotli has no APPNOTE ID. OTEZIP's private method stores an RFC 7932 stream. */
#define OTEZIP_METHOD_BROTLI  0x5242
/* Legacy OTEZIP's private raw format shares method 97 with WavPack. */
#define OTEZIP_METHOD_LEGACY_BROTLI 97
/* LZ4 has no APPNOTE ID; method 94 is MP3 there. */
#define OTEZIP_METHOD_LZ4     94
/* Apple LZFSE shares method 99 with AE-x encryption. */
#define OTEZIP_METHOD_APPLE_LZFSE 99
/* Private legacy OTEZIP encoding. */
#define OTEZIP_METHOD_LZFSE  100

// Compression buffer sizing constants
#define OTEZIP_LZMA_HEADER_SIZE       13 /* LZMA header size */
#define OTEZIP_LZMA_OVERHEAD_RATIO    8  /* 1/8 overhead for incompressible data */

#endif /* OTEZIP_CONFIG_H */
