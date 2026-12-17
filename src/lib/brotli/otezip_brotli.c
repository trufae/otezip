/* The vendored Brotli subset behind OTEZIP's private interface. Built as its
 * own object when the build defines OTEZIP_BROTLI_SEPARATE (as Make and
 * Meson do for otezip.c too), or included by brotli.inc.c otherwise. A build
 * that compiles every file of otezip_src without that define gets an empty
 * object here and the single-file otezip.c. */

#include "../../include/otezip/config.h"

#if OTEZIP_ENABLE_BROTLI && (defined(OTEZIP_BROTLI_SEPARATE) || defined(OTEZIP_BROTLI_FN))

#include <stdlib.h>
#include <string.h>
#include "otezip_brotli.h"
#include "codec.inc.c"

OTEZIP_BROTLI_FN void *otezip_brotli_decoder_new(otezip_brotli_alloc_fn alloc,
	otezip_brotli_free_fn release, void *opaque) {
	return BrotliDecoderCreateInstance (alloc, release, opaque);
}

OTEZIP_BROTLI_FN void otezip_brotli_decoder_free(void *decoder) {
	BrotliDecoderDestroyInstance (decoder);
}

OTEZIP_BROTLI_FN int otezip_brotli_decoder_run(void *decoder, size_t *avail_in,
	const uint8_t **next_in, size_t *avail_out, uint8_t **next_out) {
	switch (BrotliDecoderDecompressStream (decoder, avail_in, next_in, avail_out, next_out, NULL)) {
	case BROTLI_DECODER_RESULT_SUCCESS:
		return OTEZIP_BROTLI_DONE;
	case BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT:
		return OTEZIP_BROTLI_NEEDS_OUTPUT;
	case BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT:
		return OTEZIP_BROTLI_NEEDS_INPUT;
	default:
		return OTEZIP_BROTLI_ERROR;
	}
}

/* The one-pass encoder works on <= 256 KiB independently of prior input.
 * Carry its final partial byte into the next fragment of the same stream. */
#define OTEZIP_BROTLI_FRAGMENT (1u << 18)

static unsigned otezip_brotli_hash_slots(size_t input_size) {
	unsigned slots = 1u << 9;
	while (slots < input_size && slots < (1u << 15)) {
		slots <<= 2;
	}
	return slots;
}

OTEZIP_BROTLI_FN int otezip_brotli_compress(const uint8_t *in, size_t n,
	uint8_t *out, size_t out_size, size_t *out_len) {
	size_t fragment = n < OTEZIP_BROTLI_FRAGMENT? n: OTEZIP_BROTLI_FRAGMENT;
	unsigned slots = otezip_brotli_hash_slots (fragment);
	/* Upstream's scratch bound includes space for wide bit writes and for
	 * trying a compressed fragment before falling back to raw bytes. */
	uint8_t *scratch = malloc (2 * fragment + 503);
	int *table = malloc (slots * sizeof (int));
	if (!scratch || !table) {
		free (scratch);
		free (table);
		return OTEZIP_BROTLI_ERROR;
	}
	BrotliOnePassArena arena = { 0 };
	BrotliInitCommandPrefixCodes (&arena);
	size_t input_pos = 0, output_pos = 0;
	uint8_t carry = 3; /* RFC 7932 WBITS = 18, encoded in four bits. */
	size_t carry_bits = 4;
	int ret = OTEZIP_BROTLI_NEEDS_OUTPUT;
	while (input_pos < n) {
		size_t len = n - input_pos;
		if (len > fragment) {
			len = fragment;
		}
		unsigned block_slots = otezip_brotli_hash_slots (len);
		memset (table, 0, block_slots * sizeof (int));
		scratch[0] = carry;
		size_t bits = carry_bits;
		int last = len == n - input_pos;
		BrotliCompressFragmentFast (&arena, in + input_pos, len, last,
			table, block_slots, &bits, scratch);
		size_t bytes = bits >> 3;
		if (bytes >= out_size - output_pos) {
			break;
		}
		memcpy (out + output_pos, scratch, bytes);
		output_pos += bytes;
		input_pos += len;
		if (last) {
			ret = OTEZIP_BROTLI_DONE;
			break;
		}
		carry_bits = bits & 7;
		carry = carry_bits? scratch[bytes] & ((1u << carry_bits) - 1): 0;
	}
	free (table);
	free (scratch);
	*out_len = output_pos;
	return ret;
}

#else
typedef int otezip_brotli_disabled;
#endif
