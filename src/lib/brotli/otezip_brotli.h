/* Private interface between OTEZIP and its vendored Brotli subset.
 *
 * otezip_brotli.c compiles as its own translation unit, so edits to OTEZIP
 * never recompile the vendor code. Single-file embedders get the same code
 * through brotli.inc.c, which includes otezip_brotli.c with static linkage. */

#ifndef OTEZIP_BROTLI_H
#define OTEZIP_BROTLI_H

#include <stddef.h>
#include <stdint.h>

#ifndef OTEZIP_BROTLI_FN
#define OTEZIP_BROTLI_FN
#endif

enum {
	OTEZIP_BROTLI_ERROR,
	OTEZIP_BROTLI_DONE,
	OTEZIP_BROTLI_NEEDS_INPUT,
	OTEZIP_BROTLI_NEEDS_OUTPUT
};

typedef void *(*otezip_brotli_alloc_fn)(void *opaque, size_t size);
typedef void (*otezip_brotli_free_fn)(void *opaque, void *ptr);

/* RFC 7932 streaming decoder. All allocations go through alloc/free. */
OTEZIP_BROTLI_FN void *otezip_brotli_decoder_new(otezip_brotli_alloc_fn alloc,
	otezip_brotli_free_fn release, void *opaque);
OTEZIP_BROTLI_FN void otezip_brotli_decoder_free(void *decoder);
/* Returns one of the OTEZIP_BROTLI_* results and advances the buffers. */
OTEZIP_BROTLI_FN int otezip_brotli_decoder_run(void *decoder, size_t *avail_in,
	const uint8_t **next_in, size_t *avail_out, uint8_t **next_out);

/* Compresses in[0..n) into one RFC 7932 stream in out[0..out_size).
 * Returns OTEZIP_BROTLI_DONE and sets *out_len, OTEZIP_BROTLI_NEEDS_OUTPUT
 * when the stream would not be smaller than out_size, or OTEZIP_BROTLI_ERROR
 * when memory runs out. */
OTEZIP_BROTLI_FN int otezip_brotli_compress(const uint8_t *in, size_t n,
	uint8_t *out, size_t out_size, size_t *out_len);

#endif
