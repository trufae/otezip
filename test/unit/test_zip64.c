#define _FILE_OFFSET_BITS 64
#include <otezip/zip.h>
#include <unistd.h>

static char path[] = "/tmp/otezip-count-XXXXXX";

#define CHECK(expr) do { if (!(expr)) { \
	fprintf (stderr, "line %d failed: %s\n", __LINE__, #expr); \
	exit (1); \
} } while (0)

static void cleanup(void) {
	unlink (path);
}

static void grow(unsigned from, unsigned to) {
	zip_t *za = zip_open (path, ZIP_CREATE | (from? 0: ZIP_TRUNCATE), NULL);
	CHECK (za && zip_get_num_files (za) == from);
	for (unsigned i = from; i < to; i++) {
		char name[16];
		snprintf (name, sizeof (name), "file%u", i);
		zip_source_t *src = zip_source_buffer (za, name, strlen (name), 0);
		CHECK (src && zip_file_add (za, name, src, 0) == i);
	}
	CHECK (zip_close (za) == 0);

	FILE *fp = fopen (path, "rb");
	uint8_t tail[98];
	CHECK (fp && fseek (fp, -(long)sizeof (tail), SEEK_END) == 0);
	long start = ftell (fp);
	CHECK (fread (tail, 1, sizeof (tail), fp) == sizeof (tail));
	CHECK (fclose (fp) == 0);
	CHECK (otezip_read_le32 (tail + 76) == 0x06054b50);
	CHECK (otezip_read_le32 (tail + 84) == UINT32_MAX);
	if (to == UINT16_MAX) {
		CHECK (otezip_read_le32 (tail + 88) + otezip_read_le32 (tail + 92) == (uint64_t)start + 76);
	} else {
		CHECK (otezip_read_le32 (tail) == 0x06064b50);
		CHECK (otezip_read_le64 (tail + 32) == to);
		CHECK (otezip_read_le32 (tail + 56) == 0x07064b50);
		CHECK (otezip_read_le64 (tail + 64) == (uint64_t)start);
	}
}

static void check_entry(zip_t *za, unsigned index) {
	char name[16], data[16];
	int len = snprintf (name, sizeof (name), "file%u", index);
	zip_file_t *file = zip_fopen_index (za, index, 0);
	CHECK (file && zip_fread (file, data, sizeof (data)) == len);
	CHECK (!memcmp (data, name, len));
	CHECK (zip_fclose (file) == 0);
}

/* A sparse prefix puts both the local header and directory beyond 4 GiB. */
static void check_offsets(void) {
	uint64_t offset = (1ULL << 32) + 123;
	zip_t *za = zip_open (path, ZIP_CREATE | ZIP_TRUNCATE, NULL);
	CHECK (za);
	za->write_offset = offset;
	zip_source_t *src = zip_source_buffer (za, "file0", 5, 0);
	CHECK (src && zip_file_add (za, "file0", src, 0) == 0);
	CHECK (zip_close (za) == 0);
	za = zip_open (path, ZIP_RDONLY, NULL);
	CHECK (za && za->entries[0].local_hdr_ofs == offset);
	check_entry (za, 0);
	CHECK (zip_close (za) == 0);
}

int main(void) {
	int fd = mkstemp (path);
	CHECK (fd >= 0);
	atexit (cleanup);
	close (fd);
	check_offsets ();
	grow (0, 65535);
	grow (65535, 65536);
	grow (65536, 100000);
	zip_t *za = zip_open (path, ZIP_RDONLY, NULL);
	CHECK (za && zip_get_num_files (za) == 100000);
	check_entry (za, 0);
	check_entry (za, 65535);
	check_entry (za, 99999);
	CHECK (zip_close (za) == 0);
	return 0;
}
