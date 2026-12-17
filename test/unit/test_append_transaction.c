#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <sys/xattr.h>
#endif

/* Inject a short write only into the append transaction's output stream. */
static FILE *fault_stream;
static FILE *fault_close;
static unsigned writes_before_fault;

static size_t test_fwrite(const void *data, size_t size, size_t count, FILE *fp) {
	if (fp == fault_stream && count && writes_before_fault-- == 0) {
		fault_stream = NULL;
		return fwrite (data, size, count - 1, fp);
	}
	return fwrite (data, size, count, fp);
}

static int test_fclose(FILE *fp) {
	if (fp == fault_close) {
		fault_close = NULL;
		fclose (fp);
		return EOF;
	}
	return fclose (fp);
}

#define fwrite test_fwrite
#define fclose test_fclose
#include "../../src/lib/otezip.c"
#undef fwrite
#undef fclose

#define CHECK(expr) do { \
	if (!(expr)) { \
		fprintf (stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
		exit (1); \
	} \
} while (0)

static int add_text(zip_t *archive, const char *name, const char *text) {
	zip_source_t *src = zip_source_buffer (archive, text, strlen (text), 0);
	CHECK (src);
	int ret = zip_file_add (archive, name, src, 0) < 0? -1: 0;
	if (ret != 0) {
		zip_source_free (src);
	}
	return ret;
}

static size_t read_zip(const char *path, uint8_t bytes[512]) {
	FILE *fp = fopen (path, "rb");
	CHECK (fp);
	size_t n = fread (bytes, 1, 512, fp);
	CHECK (feof (fp) && !ferror (fp));
	CHECK (fclose (fp) == 0);
	return n;
}

static void check_original(const char *path, const uint8_t *saved, size_t size) {
	uint8_t now[512];
	CHECK (read_zip (path, now) == size);
	CHECK (memcmp (saved, now, size) == 0);
}

static void check_entry(zip_file_t *entry, const char *text) {
	CHECK (entry);
	uint8_t buf[64];
	CHECK (zip_fread (entry, buf, sizeof (buf)) == (zip_int64_t)strlen (text));
	CHECK (memcmp (buf, text, strlen (text)) == 0);
	CHECK (zip_fread (entry, buf, sizeof (buf)) == 0);
	CHECK (zip_fclose (entry) == 0);
}

static void check_cloexec(FILE *fp) {
	int flags = fcntl (fileno (fp), F_GETFD);
	CHECK (flags >= 0 && (flags & FD_CLOEXEC));
}

enum append_fault { PAYLOAD_WRITE, DIRECTORY_WRITE, OUTPUT_CLOSE };

static void check_failed_append(const char *path, const uint8_t *saved, size_t size, enum append_fault fault) {
	zip_t *archive = zip_open (path, ZIP_CREATE, NULL);
	CHECK (archive);
	zip_file_t *entry = zip_fopen_index (archive, 0, 0);
	CHECK (entry);
	if (fault != PAYLOAD_WRITE) {
		CHECK (add_text (archive, "appended", "will not be published") == 0);
		if (fault == DIRECTORY_WRITE) {
			writes_before_fault = 0;
			fault_stream = archive->fp;
		} else {
			fault_close = archive->fp;
		}
	} else {
		/* Let the new entry header and name write before failing its data. */
		writes_before_fault = 2;
		fault_stream = archive->fp;
		CHECK (add_text (archive, "appended", "will not be published") == -1);
	}
	CHECK (zip_close (archive) == -1);
	CHECK (!fault_stream && !fault_close);
	/* A failed close keeps the handle, and the original, until discarded */
	CHECK (zip_get_num_files (archive) == (fault == PAYLOAD_WRITE? 1u: 2u));
	check_original (path, saved, size);
	zip_discard (archive);
	check_original (path, saved, size);
	check_entry (entry, "initial data");
}

/* ZIP_TRUNCATE stages a replacement: failures and discards keep the original */
static void check_failed_truncate(const char *path, const uint8_t *saved, size_t size, enum append_fault fault) {
	zip_t *archive = zip_open (path, ZIP_CREATE | ZIP_TRUNCATE, NULL);
	CHECK (archive);
	CHECK (zip_get_num_files (archive) == 0);
	check_original (path, saved, size);
	CHECK (add_text (archive, "replacement", "will not be published") == 0);
	if (fault == DIRECTORY_WRITE) {
		writes_before_fault = 0;
		fault_stream = archive->fp;
	} else if (fault == OUTPUT_CLOSE) {
		fault_close = archive->fp;
	}
	if (fault != PAYLOAD_WRITE) {
		CHECK (zip_close (archive) == -1);
		CHECK (!fault_stream && !fault_close);
	}
	check_original (path, saved, size);
	zip_discard (archive);
	check_original (path, saved, size);
}

/* A new archive exists only once its close succeeds */
static void check_failed_create(const char *path, enum append_fault fault) {
	zip_t *archive = zip_open (path, ZIP_CREATE | ZIP_EXCL, NULL);
	CHECK (archive);
	CHECK (add_text (archive, "new", "will not be published") == 0);
	if (fault == DIRECTORY_WRITE) {
		writes_before_fault = 0;
		fault_stream = archive->fp;
	} else if (fault == OUTPUT_CLOSE) {
		fault_close = archive->fp;
	}
	if (fault != PAYLOAD_WRITE) {
		CHECK (zip_close (archive) == -1);
		CHECK (!fault_stream && !fault_close);
	}
	zip_discard (archive);
	CHECK (access (path, F_OK) != 0 && errno == ENOENT);
}

int main(void) {
	char dir[] = "/tmp/otezip-append-XXXXXX";
	CHECK (mkdtemp (dir));
	char path[sizeof (dir) + sizeof ("/original.zip")];
	char other[sizeof (dir) + sizeof ("/replacement.zip")];
	snprintf (path, sizeof (path), "%s/original.zip", dir);
	snprintf (other, sizeof (other), "%s/replacement.zip", dir);
	zip_t *archive = zip_open (path, ZIP_CREATE, NULL);
	CHECK (archive);
	CHECK (add_text (archive, "original", "initial data") == 0);
	CHECK (zip_close (archive) == 0);
	CHECK (chmod (path, 0640) == 0);
#if defined(__APPLE__) || defined(__linux__)
	const char attr[] = "user.otezip-append-test";
	const uint8_t expected[] = { 0x31, 0x00, 0x32 };
#ifdef __APPLE__
	CHECK (setxattr (path, attr, expected, sizeof (expected), 0, 0) == 0);
#else
	CHECK (setxattr (path, attr, expected, sizeof (expected), 0) == 0);
#endif
#endif
	uint8_t original[512];
	size_t size = read_zip (path, original);

	CHECK (link (path, other) == 0);
	CHECK (zip_open (path, ZIP_CREATE, NULL) == NULL);
	check_original (path, original, size);
	check_original (other, original, size);
	CHECK (unlink (other) == 0);

	check_failed_append (path, original, size, PAYLOAD_WRITE);
	check_failed_append (path, original, size, DIRECTORY_WRITE);
	check_failed_append (path, original, size, OUTPUT_CLOSE);
	/* PAYLOAD_WRITE here means discarding without a failed close */
	check_failed_truncate (path, original, size, PAYLOAD_WRITE);
	check_failed_truncate (path, original, size, DIRECTORY_WRITE);
	check_failed_truncate (path, original, size, OUTPUT_CLOSE);
	check_failed_create (other, PAYLOAD_WRITE);
	check_failed_create (other, DIRECTORY_WRITE);
	check_failed_create (other, OUTPUT_CLOSE);

	archive = zip_open (path, ZIP_CREATE, NULL);
	CHECK (archive);
	CHECK (zip_open (path, ZIP_CREATE, NULL) == NULL);
	CHECK (zip_close (archive) == 0);
	check_original (path, original, size);

	archive = zip_open (path, ZIP_CREATE, NULL);
	CHECK (archive);
	check_cloexec (archive->fp);
	check_cloexec (archive->input->append->original);
	CHECK (add_text (archive, "appended", "new data") == 0);
	check_original (path, original, size);
	zip_file_t *reader = zip_fopen_index (archive, 1, 0);
	CHECK (reader);
	CHECK (zip_close (archive) == 0);
	check_cloexec (reader->budget->fp);
	check_entry (reader, "new data");
#if defined(__APPLE__) || defined(__linux__)
	uint8_t value[sizeof (expected)];
#ifdef __APPLE__
	CHECK (getxattr (path, attr, value, sizeof (value), 0, 0) == sizeof (value));
#else
	CHECK (getxattr (path, attr, value, sizeof (value)) == sizeof (value));
#endif
	CHECK (memcmp (value, expected, sizeof (value)) == 0);
#endif
	struct stat mode;
	CHECK (stat (path, &mode) == 0 && (mode.st_mode & 0777) == 0640);
	archive = zip_open (path, ZIP_RDONLY, NULL);
	CHECK (archive && zip_get_num_files (archive) == 2);
	check_entry (zip_fopen_index (archive, 0, 0), "initial data");
	check_entry (zip_fopen_index (archive, 1, 0), "new data");
	CHECK (zip_close (archive) == 0);

	/* An intervening replacement must win over the stale transaction. */
	archive = zip_open (path, ZIP_CREATE, NULL);
	CHECK (archive);
	CHECK (add_text (archive, "stale", "stale update") == 0);
	zip_t *replacement = zip_open (other, ZIP_CREATE, NULL);
	CHECK (replacement);
	CHECK (add_text (replacement, "replacement", "newer update") == 0);
	CHECK (zip_close (replacement) == 0);
	size = read_zip (other, original);
	CHECK (rename (other, path) == 0);
	CHECK (zip_close (archive) == -1);
	check_original (path, original, size);
	zip_discard (archive);
	check_original (path, original, size);

	/* A successful truncation replaces the contents and keeps the mode. A
	 * second hard link keeps the old contents, as with unlink and create. */
	CHECK (chmod (path, 0640) == 0);
	CHECK (link (path, other) == 0);
	archive = zip_open (path, ZIP_CREATE | ZIP_TRUNCATE, NULL);
	CHECK (archive);
	CHECK (add_text (archive, "only", "replaced") == 0);
	CHECK (zip_close (archive) == 0);
	check_original (other, original, size);
	CHECK (unlink (other) == 0);
	CHECK (stat (path, &mode) == 0 && (mode.st_mode & 0777) == 0640);
	archive = zip_open (path, ZIP_RDONLY, NULL);
	CHECK (archive && zip_get_num_files (archive) == 1);
	check_entry (zip_fopen_index (archive, 0, 0), "replaced");
	CHECK (zip_close (archive) == 0);

	CHECK (unlink (path) == 0);
	CHECK (rmdir (dir) == 0); /* No failed transaction left a staging file. */
	puts ("TEST PASSED: Appends publish only on success.");
	return 0;
}
