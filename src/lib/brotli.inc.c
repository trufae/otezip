/* RFC 7932 and legacy OTEZIP Brotli adapters. */

/* OTEZIP_BROTLI_SEPARATE means the build links brotli/otezip_brotli.c as its
 * own object, so edits here or in the vendor code rebuild only one side. */
#ifdef OTEZIP_BROTLI_SEPARATE
#include "brotli/otezip_brotli.h"
#else
#define OTEZIP_BROTLI_FN static
#include "brotli/otezip_brotli.c"
#endif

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
	strm->state = otezip_brotli_decoder_new (otezip_brotli_alloc, otezip_brotli_free, strm->opaque);
	return strm->state? Z_OK: Z_MEM_ERROR;
}

static int otezip_brotli_decode_end(z_stream *strm) {
	otezip_brotli_decoder_free (strm->state);
	return Z_OK;
}

static int otezip_brotli_decode(z_stream *strm, int flush) {
	size_t in = strm->avail_in, out = strm->avail_out;
	int ret = otezip_brotli_decoder_run (strm->state, &in,
		(const uint8_t **)&strm->next_in, &out, &strm->next_out);
	strm->total_in += strm->avail_in - in;
	strm->total_out += strm->avail_out - out;
	strm->avail_in = (uInt)in;
	strm->avail_out = (uInt)out;
	switch (ret) {
	case OTEZIP_BROTLI_DONE:
		return Z_STREAM_END;
	case OTEZIP_BROTLI_NEEDS_OUTPUT:
		return Z_OK;
	case OTEZIP_BROTLI_NEEDS_INPUT:
		return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
	default:
		return Z_DATA_ERROR;
	}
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
	size_t used = 0;
	switch (otezip_brotli_compress (strm->next_in, strm->avail_in,
			strm->next_out, strm->avail_out, &used)) {
	case OTEZIP_BROTLI_DONE:
		break;
	case OTEZIP_BROTLI_NEEDS_OUTPUT:
		return Z_BUF_ERROR;
	default:
		return Z_MEM_ERROR;
	}
	strm->total_in += strm->avail_in;
	strm->next_in += strm->avail_in;
	strm->avail_in = 0;
	strm->next_out += used;
	strm->avail_out -= (uInt)used;
	strm->total_out += used;
	return Z_STREAM_END;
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
