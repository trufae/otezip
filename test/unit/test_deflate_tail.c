#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define MDEFLATE_IMPLEMENTATION
#include "../../src/lib/deflate.inc.c"

/* Fixed block: six 0xFF literals (9 bits each) and end of block, exactly 64 bits.
 * The last literal and the end of block code are both decoded from bits already
 * buffered after the final input byte was loaded. */
static const uint8_t six_ff[] = { 0xfb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01 };

static int test_short_match_copies(void) {
	static const uint8_t source[] = "abcdefghijklmnopqrstuvwxyz";
	uint8_t output[sizeof (source)];
	for (unsigned length = 3; length <= 16; length++) {
		memset (output, 0, sizeof (output));
		copy_match_bytes (output + 1, source + 1, length);
		if (memcmp (output + 1, source + 1, length) != 0 || output[0] || output[length + 1]) {
			fprintf (stderr, "FAIL: exact-width copy of %u bytes\n", length);
			return 1;
		}
	}
	return 0;
}

static int test_fast_lookahead(void) {
	enum { pattern_size = 4096 };
	uint8_t data[3 * pattern_size], encoded[2 * sizeof (data)], decoded[sizeof (data) + 1];
	for (size_t i = 0; i < pattern_size / 2; i++) {
		data[i] = (uint8_t)((i / 17) % 13);
	}
	uint32_t prng = 1729;
	for (size_t i = pattern_size / 2; i < pattern_size; i++) {
		prng = prng * 1664525u + 1013904223u;
		data[i] = (uint8_t)(prng >> 24);
	}
	/* Later copies of the pattern can reference history from previous reads. */
	memcpy (data + pattern_size, data, pattern_size);
	memcpy (data + 2 * pattern_size, data, pattern_size);
	z_stream strm = { 0 };
	if (deflateInit2 (&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
		return 1;
	}
	strm.next_in = data;
	strm.avail_in = sizeof (data);
	strm.next_out = encoded;
	strm.avail_out = sizeof (encoded) - 8;
	int ret = deflate (&strm, Z_FINISH);
	size_t encoded_size = strm.total_out;
	deflateEnd (&strm);
	if (ret != Z_STREAM_END) {
		return 1;
	}
	memset (encoded + encoded_size, 0xa5, 8);

	/* Zero selects a small initial read followed by a large read. */
	static const unsigned chunks[] = { 257, 258, 259, 1031, sizeof (decoded), 0 };
	for (size_t i = 0; i < sizeof (chunks) / sizeof (chunks[0]); i++) {
		memset (&strm, 0, sizeof (strm));
		if (inflateInit2 (&strm, -MAX_WBITS) != Z_OK) {
			return 1;
		}
		strm.next_in = encoded;
		strm.avail_in = (uInt)encoded_size + 8;
		do {
			unsigned left = (unsigned)(sizeof (decoded) - strm.total_out);
			unsigned chunk = chunks[i];
			if (!chunk) {
				chunk = strm.total_out? sizeof (decoded): 257;
			}
			strm.next_out = decoded + strm.total_out;
			strm.avail_out = left < chunk? left: chunk;
			uLong before = strm.total_out;
			ret = inflate (&strm, Z_FINISH);
			if (ret != Z_STREAM_END && strm.total_out == before) {
				break;
			}
		} while (ret == Z_OK && strm.total_out < sizeof (decoded));
		int valid = ret == Z_STREAM_END && strm.total_out == sizeof (data) &&
			strm.total_in == encoded_size && strm.avail_in == 8 &&
			memcmp (data, decoded, sizeof (data)) == 0;
		inflateEnd (&strm);
		if (!valid) {
			fprintf (stderr, "FAIL: DEFLATE lookahead with %u-byte output chunks\n", chunks[i]);
			return 1;
		}
	}
	return 0;
}

int main(void) {
	uint8_t out[16];
	z_stream strm = { 0 };
	if (inflateInit2 (&strm, -MAX_WBITS) != Z_OK) {
		printf ("FAIL: inflateInit2\n");
		return 1;
	}
	strm.next_in = (uint8_t *)six_ff;
	strm.avail_in = sizeof (six_ff);
	strm.next_out = out;
	strm.avail_out = sizeof (out);
	int ret = inflate (&strm, Z_FINISH);
	size_t len = strm.total_out;
	inflateEnd (&strm);
	if (ret != Z_STREAM_END || len != 6 || memcmp (out, "\xff\xff\xff\xff\xff\xff", 6)) {
		printf ("FAIL: stream ending in buffered bits (ret=%d len=%zu)\n", ret, len);
		return 1;
	}
	return test_short_match_copies () || test_fast_lookahead ();
}
