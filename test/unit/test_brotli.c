#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/include/otezip/zip.h"

#if OTEZIP_ENABLE_BROTLI
#include "../../src/lib/crc32.inc.c"

static const char text[] = "The international organization described the transformation of information.\n";
enum { TEXT_SIZE = sizeof (text) - 1, VECTOR_SIZE = 10000 * TEXT_SIZE };

/* 10,000 copies of text, produced with brotli -q 11 --lgwin=24. */
static const uint8_t vector[] = {
	0x5f, 0xbf, 0x98, 0x8b, 0x5e, 0x02, 0x20, 0x83, 0x11, 0xe6, 0x30, 0xd8,
	0x80, 0x43, 0xcf, 0x02, 0x59, 0xc6, 0xf1, 0x4e, 0x0c, 0xb2, 0xf7, 0xb1,
	0x0f, 0x78, 0x4e, 0xef, 0x02, 0xb9, 0xa0, 0x00, 0
};

static zip_t *open_member(uint16_t method, const uint8_t *payload, size_t compressed_size,
		uint32_t size, uint32_t crc) {
	size_t local_size = 31 + compressed_size;
	enum { CENTRAL_SIZE = 47, END_SIZE = 22 };
	size_t archive_size = local_size + CENTRAL_SIZE + END_SIZE;
	uint8_t *archive = calloc (1, archive_size);
	if (!archive) {
		abort ();
	}
	uint8_t *central = archive + local_size;
	uint8_t *end = central + CENTRAL_SIZE;
	otezip_write_le32 (archive, 0x04034b50);
	otezip_write_le16 (central + 4, 20);
	otezip_write_le32 (central, 0x02014b50);
	for (unsigned i = 0; i < 2; i++) {
		uint8_t *hdr = i? central + 2: archive;
		otezip_write_le16 (hdr + 4, 20);
		otezip_write_le16 (hdr + 8, method);
		otezip_write_le32 (hdr + 14, crc);
		otezip_write_le32 (hdr + 18, (uint32_t)compressed_size);
		otezip_write_le32 (hdr + 22, size);
		otezip_write_le16 (hdr + 26, 1);
	}
	archive[30] = central[46] = 'x';
	memcpy (archive + 31, payload, compressed_size);
	otezip_write_le32 (end, 0x06054b50);
	otezip_write_le16 (end + 8, 1);
	otezip_write_le16 (end + 10, 1);
	otezip_write_le32 (end + 12, CENTRAL_SIZE);
	otezip_write_le32 (end + 16, (uint32_t)local_size);

	zip_source_t *src = zip_source_buffer_create (archive, archive_size, 1, NULL);
	if (!src) {
		abort ();
	}
	zip_t *za = zip_open_from_source (src, ZIP_RDONLY, NULL);
	if (!za) {
		zip_source_free (src);
		abort ();
	}
	return za;
}

static int check_member(const char *label, zip_t *za, uint32_t size, size_t step, int valid) {
	zip_file_t *entry = zip_fopen_index (za, 0, 0);
	/* A reader keeps its budget and source alive after the archive closes. */
	zip_close (za);
	size_t pos = 0;
	int success = 0;
	if (entry) {
		uint8_t buf[4096];
		zip_int64_t n;
		while ((n = zip_fread (entry, buf, step)) > 0) {
			if (valid) {
				for (size_t i = 0; i < (size_t)n; i++) {
					if (buf[i] != (uint8_t)text[(pos + i) % TEXT_SIZE]) {
						fprintf (stderr, "%s: bytes differ at offset %zu\n", label, pos + i);
						zip_fclose (entry);
						return 1;
					}
				}
			}
			pos += (size_t)n;
		}
		success = n == 0;
		zip_fclose (entry);
	}
	if (success != valid || (valid && pos != size)) {
		fprintf (stderr, "%s: unexpected result after %zu bytes\n", label, pos);
		return 1;
	}
	return 0;
}

static int check_legacy(void) {
	uint8_t legacy[17 + TEXT_SIZE];
	uint32_t crc = otezip_crc32 (0, text, TEXT_SIZE);
	memcpy (legacy, "BROT\x01", 5);
	otezip_write_le64 (legacy + 5, TEXT_SIZE);
	otezip_write_le32 (legacy + 13, crc);
	memcpy (legacy + 17, text, TEXT_SIZE);
	zip_t *za = open_member (OTEZIP_METHOD_LEGACY_BROTLI, legacy, sizeof (legacy), TEXT_SIZE, crc);
	int failed = check_member ("legacy flag required", za, TEXT_SIZE, 4096, 0);

	za = open_member (OTEZIP_METHOD_LEGACY_BROTLI, legacy, sizeof (legacy), TEXT_SIZE, crc);
	if (otezip_set_legacy_codecs (za, 1)) {
		abort ();
	}
	failed |= check_member ("legacy raw", za, TEXT_SIZE, 1, 1);
	return failed;
}

int main(void) {
	uint32_t crc = 0;
	for (unsigned i = 0; i < 10000; i++) {
		crc = otezip_crc32 (crc, text, TEXT_SIZE);
	}
	size_t compressed_size = sizeof (vector) - 1;
	uint16_t method = OTEZIP_METHOD_BROTLI;
	int failed = check_member ("reference Brotli stream", open_member (method, vector,
		compressed_size, VECTOR_SIZE, crc), VECTOR_SIZE, 3721, 1);
	failed |= check_member ("single-byte reads", open_member (method, vector,
		compressed_size, VECTOR_SIZE, crc), VECTOR_SIZE, 1, 1);
	static const uint8_t empty[] = { 0x06 };
	failed |= check_member ("empty stream", open_member (method, empty, sizeof (empty), 0, 0), 0, 1, 1);
	failed |= check_member ("missing stream", open_member (method, empty, 0, 0, 0), 0, 1, 0);
	failed |= check_member ("truncated stream", open_member (method, vector,
		compressed_size - 1, VECTOR_SIZE, crc), VECTOR_SIZE, 4096, 0);
	failed |= check_member ("trailing input", open_member (method, vector,
		compressed_size + 1, VECTOR_SIZE, crc), VECTOR_SIZE, 4096, 0);
	failed |= check_member ("excess output", open_member (method, vector,
		compressed_size, VECTOR_SIZE - 1, crc), VECTOR_SIZE - 1, 4096, 0);
	failed |= check_member ("short output", open_member (method, vector,
		compressed_size, VECTOR_SIZE + 1, crc), VECTOR_SIZE + 1, 4096, 0);
	failed |= check_member ("wrong CRC", open_member (method, vector,
		compressed_size, VECTOR_SIZE, crc ^ 1), VECTOR_SIZE, 4096, 0);
	zip_t *za = open_member (method, vector, compressed_size, VECTOR_SIZE, crc);
	otezip_limits limits = { VECTOR_SIZE, 65536, 1000, 1024 * 1024 };
	if (otezip_set_limits (za, &limits)) {
		abort ();
	}
	failed |= check_member ("decoder memory limit", za, VECTOR_SIZE, 4096, 0);
	return failed | check_legacy ();
}
#else
int main(void) {
	return 0;
}
#endif
