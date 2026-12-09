#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef BENCHMARK_LIBZIP
#include <zip.h>
#else
#include <otezip/zip.h>
#include "crc32.inc.c"
#endif

#define READ_CHUNK 65536u

static double now(void) {
	struct timespec ts;
	if (clock_gettime (CLOCK_MONOTONIC, &ts) != 0) {
		perror ("clock_gettime");
		exit (1);
	}
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int read_archive(const char *path, uint64_t *total) {
#ifndef BENCHMARK_LIBZIP
	otezip_verify_crc = 1;
#endif
	zip_t *archive = zip_open (path, ZIP_RDONLY, NULL);
	if (!archive) {
		return -1;
	}
#ifdef BENCHMARK_LIBZIP
	zip_uint64_t count = (zip_uint64_t)zip_get_num_entries (archive, 0);
#else
	zip_uint64_t count = zip_get_num_files (archive);
#endif
	int ret = 0;
	uint8_t buf[READ_CHUNK];
	for (zip_uint64_t i = 0; i < count; i++) {
		zip_file_t *entry = zip_fopen_index (archive, i, 0);
		if (!entry) {
			ret = -1;
			break;
		}
		zip_int64_t n;
		while ((n = zip_fread (entry, buf, sizeof (buf))) > 0) {
			*total += (uint64_t)n;
		}
		if (zip_fclose (entry) != 0 || n < 0) {
			ret = -1;
			break;
		}
	}
	return zip_close (archive) != 0? -1: ret;
}

#ifndef BENCHMARK_LIBZIP
static volatile uint32_t crc_result;

static int read_raw(const char *path, int checksum_only, uint64_t *total) {
	int fd = open (path, O_RDONLY);
	if (fd < 0) {
		return -1;
	}
	struct stat st;
	uint8_t buf[READ_CHUNK];
	if (fstat (fd, &st) != 0 || st.st_size < (off_t)sizeof (buf) ||
		(checksum_only && pread (fd, buf, sizeof (buf), 0) != (ssize_t)sizeof (buf))) {
		close (fd);
		return -1;
	}
	uint64_t size = (uint64_t)st.st_size;
	uint32_t crc = 0;
	while (*total < size) {
		uint64_t remaining = size - *total;
		size_t want = remaining < sizeof (buf)? (size_t)remaining: sizeof (buf);
		if (checksum_only) {
			crc = otezip_crc32 (crc, buf, want);
			*total += want;
		} else {
			ssize_t n = pread (fd, buf, want, (off_t)*total);
			if (n < 0 && errno == EINTR) {
				continue;
			}
			if (n <= 0) {
				close (fd);
				return -1;
			}
			*total += (uint64_t)n;
		}
	}
	crc_result = crc;
	return close (fd);
}
#endif

int main(int argc, char **argv) {
	if (argc != 4) {
		return 2;
	}
	char *end;
	long runs = strtol (argv[3], &end, 10);
	if (*end || runs < 1 || runs > 1000) {
		return 2;
	}
	for (long run = 0; run <= runs; run++) {
		uint64_t bytes = 0;
		double start = now ();
		int ret;
		if (!strcmp (argv[1], "archive")) {
			ret = read_archive (argv[2], &bytes);
#ifndef BENCHMARK_LIBZIP
		} else if (!strcmp (argv[1], "io") || !strcmp (argv[1], "crc")) {
			ret = read_raw (argv[2], !strcmp (argv[1], "crc"), &bytes);
#endif
		} else {
			return 2;
		}
		double seconds = now () - start;
		if (ret != 0) {
			fprintf (stderr, "Could not benchmark %s\n", argv[2]);
			return 1;
		}
		if (run) {
			printf ("%" PRIu64 " %.9f\n", bytes, seconds);
		}
	}
	return 0;
}
