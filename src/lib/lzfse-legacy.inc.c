/*
 * Private OTEZIP method 100. This legacy format stores a single raw block.
 * Apple LZFSE streams use the framed decoder in lzfse.inc.c.
 *
 * © 2025 OpenAI - o3 – MIT License.
 */

#ifndef LZFSE_MIN_H
#define LZFSE_MIN_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static size_t lzfse_write_raw_block(const uint8_t *in, size_t in_sz, uint8_t *out, size_t out_cap) {
	/* header (1) + len (4) + data; the length field is 32 bits */
	if (out_cap < 5 || in_sz > out_cap - 5 || in_sz > UINT32_MAX) {
		return 0;
	}
	out[0] = 0x06; /* uncompressed block */
	out[1] = (uint8_t)in_sz;
	out[2] = (uint8_t) (in_sz >> 8);
	out[3] = (uint8_t) (in_sz >> 16);
	out[4] = (uint8_t) (in_sz >> 24);
	memcpy (out + 5, in, in_sz);
	return 5 + in_sz;
}

size_t lzfse_compress(const void *in, size_t in_sz, void *out, size_t out_cap) {
	return lzfse_write_raw_block (in, in_sz, out, out_cap);
}

static size_t lzfse_decode_raw_block(const uint8_t *src, size_t src_sz, uint8_t *dst, size_t dst_cap) {
	if (src_sz < 5 || src[0] != 0x06) {
		return 0;
	}
	uint32_t len = (uint32_t)src[1] | ((uint32_t)src[2] << 8) |
		((uint32_t)src[3] << 16) | ((uint32_t)src[4] << 24);
	/* src_sz >= 5 here; len + 5 could wrap in 32 bits */
	if (len > src_sz - 5 || len > dst_cap) {
		return 0;
	}
	memcpy (dst, src + 5, len);
	return len;
}

size_t lzfse_decompress(const void *in, size_t in_sz, void *out, size_t out_cap) {
	return out_cap? lzfse_decode_raw_block (in, in_sz, out, out_cap): 0;
}

/* Helper: map a lzfse_{compress,decompress} result (0 = error) to zlib code */
static inline int lzfse__map_result(size_t produced, int flush) {
	if (produced == 0) {
		return Z_BUF_ERROR; /* or Z_DATA_ERROR */
	}
	return (flush == Z_FINISH)? Z_STREAM_END: Z_OK;
}

/* ---------------- Compression wrappers ---------------- */
int lzfseInit(z_stream *strm, int level) {
	(void)level; /* lzfse_min has no level tuning */
	if (!strm) {
		return Z_STREAM_ERROR;
	}
	strm->total_in = strm->total_out = 0;
	strm->state = NULL; /* no internal state needed */
	return Z_OK;
}

int lzfseCompress(z_stream *strm, int flush) {
	if (!strm || !strm->next_out || !strm->next_in) {
		return Z_STREAM_ERROR;
	}

	const size_t in_len = strm->avail_in;
	const size_t out_cap = strm->avail_out;

	if (out_cap == 0) {
		return Z_BUF_ERROR;
	}

	size_t produced = lzfse_compress (strm->next_in, in_len, strm->next_out, out_cap);

	if (produced) {
		/* advance pointers */
		strm->next_in += (uint32_t)in_len;
		strm->avail_in = 0;
		strm->next_out += (uint32_t)produced;
		strm->avail_out = (uInt) ((out_cap >= produced)? (out_cap - produced): 0);
		strm->total_in += (uint32_t)in_len;
		strm->total_out += (uint32_t)produced;
	}
	return lzfse__map_result (produced, flush);
}

int lzfseEnd(z_stream *strm) {
	(void)strm; /* nothing to free */
	return Z_OK;
}

/* ---------------- Decompression wrappers ---------------- */
int lzfseDecompressInit(z_stream *strm) {
	if (!strm) {
		return Z_STREAM_ERROR;
	}
	strm->total_in = strm->total_out = 0;
	strm->state = NULL;
	return Z_OK;
}

int lzfseDecompress(z_stream *strm, int flush) {
	if (!strm || (!strm->next_out && strm->avail_out)) {
		return Z_STREAM_ERROR;
	}

	const size_t in_len = strm->avail_in;
	const size_t out_cap = strm->avail_out;

	size_t produced = lzfse_decompress (strm->next_in, in_len, strm->next_out, out_cap);

	if (produced) {
		strm->next_in += (uint32_t)in_len;
		strm->avail_in = 0;
		strm->next_out += (uint32_t)produced;
		strm->avail_out = (uInt) (out_cap - produced);
		strm->total_in += (uint32_t)in_len;
		strm->total_out += (uint32_t)produced;
	}
	return lzfse__map_result (produced, flush);
}

int lzfseDecompressEnd(z_stream *strm) {
	(void)strm;
	return Z_OK;
}

/* ---------------- «Init2» convenience aliases ---------------- */
int lzfseCompressInit2(z_stream *strm, int level, int windowBits, int memLevel, int strategy) {
	(void)windowBits;
	(void)memLevel;
	(void)strategy;
	return lzfseInit (strm, level);
}

int lzfseDecompressInit2(z_stream *strm, int windowBits) {
	(void)windowBits;
	return lzfseDecompressInit (strm);
}

int lzfseCompressInit2_(z_stream *strm, int level, int windowBits, int memLevel, int strategy, const char *version, int stream_size) {
	(void)version;
	(void)stream_size;
	return lzfseCompressInit2 (strm, level, windowBits, memLevel, strategy);
}

int lzfseDecompressInit2_(z_stream *strm, int windowBits, const char *version, int stream_size) {
	(void)version;
	(void)stream_size;
	return lzfseDecompressInit2 (strm, windowBits);
}

#ifdef __cplusplus
}
#endif

#endif
