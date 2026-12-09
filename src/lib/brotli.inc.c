/* RFC 7932 and legacy OTEZIP Brotli adapters. */

#include "brotli/codec.inc.c"

/* Charge the decoder's actual live allocations to the archive. Its RFC 7932
 * history can grow to 16 MiB, but small entries need much less. */
typedef union {
	size_t charge;
	void *pointer;
	long double alignment;
} otezip_brotli_allocation;

static void *otezip_brotli_alloc(void *opaque, size_t size) {
	otezip_input *input = opaque;
	if (size > SIZE_MAX - sizeof (otezip_brotli_allocation)) {
		return NULL;
	}
	size += sizeof (otezip_brotli_allocation);
	if (size > input->limits.max_buffered_bytes - input->buffer_used) {
		return NULL;
	}
	otezip_brotli_allocation *p = malloc (size);
	if (!p) {
		return NULL;
	}
	p->charge = size;
	input->buffer_used += size;
	return p + 1;
}

static void otezip_brotli_free(void *opaque, void *ptr) {
	if (ptr) {
		otezip_input *input = opaque;
		otezip_brotli_allocation *p = (otezip_brotli_allocation *)ptr - 1;
		input->buffer_used -= p->charge;
		free (p);
	}
}

static int otezip_brotli_decode_init(z_stream *strm) {
	strm->state = BrotliDecoderCreateInstance (otezip_brotli_alloc, otezip_brotli_free, strm->opaque);
	return strm->state? Z_OK: Z_MEM_ERROR;
}

static int otezip_brotli_decode_end(z_stream *strm) {
	BrotliDecoderDestroyInstance (strm->state);
	return Z_OK;
}

static int otezip_brotli_decode(z_stream *strm, int flush) {
	size_t in = strm->avail_in, out = strm->avail_out;
	BrotliDecoderResult ret = BrotliDecoderDecompressStream (
		strm->state, &in, &strm->next_in, &out, &strm->next_out, NULL);
	strm->total_in += strm->avail_in - in;
	strm->total_out += strm->avail_out - out;
	strm->avail_in = (uInt)in;
	strm->avail_out = (uInt)out;
	switch (ret) {
	case BROTLI_DECODER_RESULT_SUCCESS:
		return Z_STREAM_END;
	case BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT:
		return Z_OK;
	case BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT:
		return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
	default:
		return Z_DATA_ERROR;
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

static int otezip_brotli_encode_noop(z_stream *strm) {
	(void)strm;
	return Z_OK;
}

static size_t otezip_brotli_bound(size_t n) {
	return n; /* Stop as soon as the compressed form can no longer save space. */
}

static int otezip_brotli_encode(z_stream *strm, int flush) {
	if (flush != Z_FINISH || !strm->avail_in || !strm->avail_out) {
		return Z_BUF_ERROR;
	}
	size_t fragment = strm->avail_in < OTEZIP_BROTLI_FRAGMENT? strm->avail_in: OTEZIP_BROTLI_FRAGMENT;
	unsigned slots = otezip_brotli_hash_slots (fragment);
	/* Upstream's scratch bound includes space for wide bit writes and for
	 * trying a compressed fragment before falling back to raw bytes. */
	uint8_t *scratch = malloc (2 * fragment + 503);
	int *table = malloc (slots * sizeof (int));
	if (!scratch || !table) {
		free (scratch);
		free (table);
		return Z_MEM_ERROR;
	}
	BrotliOnePassArena arena = { 0 };
	BrotliInitCommandPrefixCodes (&arena);
	size_t input_pos = 0, output_pos = 0;
	uint8_t carry = 3; /* RFC 7932 WBITS = 18, encoded in four bits. */
	size_t carry_bits = 4;
	int ret = Z_BUF_ERROR;
	while (input_pos < strm->avail_in) {
		size_t n = strm->avail_in - input_pos;
		if (n > fragment) {
			n = fragment;
		}
		unsigned block_slots = otezip_brotli_hash_slots (n);
		memset (table, 0, block_slots * sizeof (int));
		scratch[0] = carry;
		size_t bits = carry_bits;
		int last = n == strm->avail_in - input_pos;
		BrotliCompressFragmentFast (&arena, strm->next_in + input_pos, n, last,
			table, block_slots, &bits, scratch);
		size_t bytes = bits >> 3;
		if (bytes >= strm->avail_out - output_pos) {
			break;
		}
		memcpy (strm->next_out + output_pos, scratch, bytes);
		output_pos += bytes;
		input_pos += n;
		if (last) {
			ret = Z_STREAM_END;
			break;
		}
		carry_bits = bits & 7;
		carry = carry_bits? scratch[bytes] & ((1u << carry_bits) - 1): 0;
	}
	free (table);
	free (scratch);
	if (ret == Z_STREAM_END) {
		strm->next_in += input_pos;
		strm->avail_in -= (uInt)input_pos;
		strm->total_in += input_pos;
		strm->next_out += output_pos;
		strm->avail_out -= (uInt)output_pos;
		strm->total_out += output_pos;
	}
	return ret;
}

/* Method 97 in older OTEZIP archives is a raw copy preceded by its own
 * length and checksum. Only this tagged format is accepted for legacy 97. */
typedef struct {
	uint32_t remaining;
	uint32_t crc, expected_crc;
	int started;
} otezip_legacy_brotli;

static int otezip_legacy_brotli_init(z_stream *strm) {
	strm->state = calloc (1, sizeof (otezip_legacy_brotli));
	return strm->state? Z_OK: Z_MEM_ERROR;
}

static int otezip_legacy_brotli_end(z_stream *strm) {
	free (strm->state);
	return Z_OK;
}

static int otezip_legacy_brotli_decode(z_stream *strm, int flush) {
	otezip_legacy_brotli *s = strm->state;
	if (!s->started) {
		const unsigned header = 17;
		if (strm->avail_in < header) {
			return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
		}
		if (memcmp (strm->next_in, "BROT\x01", 5) != 0 || otezip_rd32 (strm->next_in + 9)) {
			return Z_DATA_ERROR;
		}
		s->remaining = otezip_rd32 (strm->next_in + 5);
		s->expected_crc = otezip_rd32 (strm->next_in + 13);
		s->started = 1;
		strm->next_in += header;
		strm->avail_in -= header;
		strm->total_in += header;
	}

	unsigned n = strm->avail_in < strm->avail_out? strm->avail_in: strm->avail_out;
	if (n > s->remaining) {
		n = s->remaining;
	}
	if (n) {
		s->crc = otezip_crc32 (s->crc, strm->next_in, n);
		memcpy (strm->next_out, strm->next_in, n);
		strm->next_in += n;
		strm->avail_in -= n;
		strm->total_in += n;
		strm->next_out += n;
		strm->avail_out -= n;
		strm->total_out += n;
		s->remaining -= n;
	}
	if (!s->remaining) {
		return s->crc == s->expected_crc? Z_STREAM_END: Z_DATA_ERROR;
	}
	return flush == Z_FINISH && strm->avail_out? Z_DATA_ERROR: Z_OK;
}
