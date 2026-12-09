#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../src/lib/crc32.inc.c"

static uint32_t reference_crc32(uint32_t initial, const uint8_t *data, size_t len) {
	uint32_t crc = ~initial;
	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (unsigned bit = 0; bit < 8; bit++) {
			crc = (crc >> 1) ^ ((crc & 1)? 0xedb88320u: 0);
		}
	}
	return ~crc;
}

int main(void) {
	if (otezip_crc32 (0, "123456789", 9) != 0xcbf43926u) {
		fprintf (stderr, "FAIL: IEEE CRC-32 check value\n");
		return 1;
	}
	static const size_t lengths[] = {
		0, 1, 7, 8, 1023, 1024, 1025, 3071, 3072, 3073, 6143, 6144, 6145, 65536
	};
	uint8_t bytes[65536 + 8];
	uint32_t prng = 1729;
	for (size_t i = 0; i < sizeof (bytes); i++) {
		prng = prng * 1664525u + 1013904223u;
		bytes[i] = (uint8_t)(prng >> 24);
	}
	for (size_t offset = 0; offset < 8; offset++) {
		const uint8_t *data = bytes + offset;
		for (size_t i = 0; i < sizeof (lengths) / sizeof (lengths[0]); i++) {
			size_t len = lengths[i];
			size_t split = len / 3;
			uint32_t expected = reference_crc32 (prng, data, len);
			uint32_t partial = otezip_crc32 (prng, data, split);
			if (otezip_crc32 (prng, data, len) != expected ||
				otezip_crc32 (partial, data + split, len - split) != expected) {
				fprintf (stderr, "FAIL: CRC-32 at offset %zu for %zu bytes\n", offset, len);
				return 1;
			}
		}
	}
	return 0;
}
