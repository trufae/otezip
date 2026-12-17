/* main.c – Command-line utility for otezip/zip.h
 * Build:  make   (or: cc -std=c99 -Isrc/include src/main.c src/lib/otezip.c -o otezip)
 * Usage:  ./otezip -l  archive.zip   # list files
 *         ./otezip -x  archive.zip   # extract into current directory
 *         ./otezip -c  archive.zip file1 file2...  # create new zip archive
 *         ./otezip -a  archive.zip file1 file2...  # add files to existing archive
 *         ./otezip -d  file.gz       # decompress gzip file (gunzip mode)
 *         ./otezip -g  file          # compress file with gzip
 */

#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
/* _POSIX_C_SOURCE alone hides O_NOFOLLOW in macOS <fcntl.h> */
#define _DARWIN_C_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "include/otezip/config.h"
#include "include/otezip/zip.h"
#include "include/otezip/zlib.h" /* deflate/inflate from otezip.c */

#include <limits.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <fcntl.h>

/* Ensure O_BINARY is available for binary-safe extraction on Windows. */
#ifndef O_BINARY
#ifdef _O_BINARY
#define O_BINARY _O_BINARY
#else
#define O_BINARY 0
#endif
#endif

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

static int g_legacy_codecs;

/* Force overwrite flag (set via -f / --force) */
static int g_force = 0;

#ifdef _WIN32
#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef S_ISREG
#define S_ISREG(mode) (((mode) & _S_IFMT) == _S_IFREG)
#endif
/* MSVC doesn't define mode_t or ssize_t; map POSIX names to CRT equivalents */
#ifdef _MSC_VER
#pragma warning(disable:4996)
typedef unsigned short mode_t;
typedef intptr_t ssize_t;
#define open _open
#define close _close
#define write _write
#endif
#else
#define OTEZIP_MKDIR(path, mode) mkdir((path),(mode))
#define OTEZIP_LSTAT(path, buf) lstat((path),(buf))
#define OTEZIP_FCHMOD(fd, mode) fchmod((fd),(mode))
#endif

/* Clamp size_t to uInt for zlib avail_in/avail_out */
#define UINT_CLAMP(x) ((uInt)(((x) > (size_t)UINT_MAX) ? UINT_MAX : (x)))

static void usage(void) {
	puts ("otezip " OTEZIP_VERSION " – minimal ZIP reader/writer\n"
	"Usage: otezip [-l | -x | -c | -a | -v | -d | -g] <archive.zip> [files...] [options]\n"
	"  -l   List contents\n"
	"  -x   Extract all files into current directory\n"
	"  -c   Create new archive with specified files\n"
	"  -a   Add files to existing archive\n"
	"  -d   Decompress gzip/deflate file (gunzip mode)\n"
	"  -g   Compress file with gzip (gzip mode)\n"
	"  -v   Show version number\n\n"
	"Options:");

	/* The library lists the methods this build can write */
	puts ("  -z <method>, -z<method>  Use compression method (default: "
#if OTEZIP_ENABLE_DEFLATE
		"deflate"
#else
		"store"
#endif
		")");
	otezip_method_info info;
	int legacy = 0;
	for (size_t i = 0; otezip_method_info_at (i, &info) == 0; i++) {
		if (info.legacy) {
			legacy = 1;
		} else {
			printf ("      %-9s %s\n", info.name, info.description);
		}
	}
	if (legacy) {
		fputs ("  --legacy-codecs Read and write private codecs of older OTEZIP releases"
#if OTEZIP_ENABLE_BROTLI
			" (also needed to read their Brotli, method 97)"
#endif
			":", stdout);
		for (size_t i = 0; otezip_method_info_at (i, &info) == 0; i++) {
			if (info.legacy) {
				printf (" %s", info.name);
			}
		}
		puts ("");
	}
	puts ("  -P<policy>, --policy=<policy>  Extraction policy for suspicious entries\n"
	"      reject (default)  - reject entries with absolute paths, empty names, '..' that escape, or symlink parents\n"
	"      strip             - remove leading '..' components that would escape (e.g., '../../a' -> 'a')\n"
	"      allow             - allow unsafe extraction (use with caution)\n");
	puts ("  --verify-crc    Fail on CRC32 mismatch (default)\n"
	"  --no-verify-crc Warn on CRC32 mismatch\n");
	puts ("  --ignore-zipbomb  Ignore zipbomb expansion checks and allow large claimed uncompressed sizes (dangerous)\n");
	puts ("  -f, --force     Overwrite existing files when extracting\n"
	"  --              Treat all following arguments as file names\n");
}

static int list_files(const char *path) {
	int err = 0;
	zip_t *za = zip_open (path, ZIP_RDONLY, &err);
	if (!za) {
		fprintf (stderr, "Failed to open %s (err=%d)\n", path, err);
		return 1;
	}

	zip_uint64_t n = zip_get_num_files (za);
	for (zip_uint64_t i = 0; i < n; ++i) {
		const char *name = NULL; /* we only have names in directory entries */
		/* mzip stores names inside entries array – expose via zip_name_locate */
		name = ((struct otezip_entry *)za->entries)[i].name; /* hack – internal */
		printf ("%3llu  %s\n", (unsigned long long)i, name? name: "<unknown>");
	}

	zip_close (za);
	return 0;
}

/* Function to create a new ZIP archive or add files to existing one */
static int create_or_add_files(const char *path, char **files, int num_files, int create_mode, int compression_method) {
	int err = 0;
	int flags = create_mode? (ZIP_CREATE | ZIP_TRUNCATE): (ZIP_CREATE);

	zip_t *za = zip_open (path, flags, &err);
	if (!za) {
		fprintf (stderr, "Failed to %s %s (err=%d)\n", create_mode? "create": "open", path, err);
		return 1;
	}

	otezip_set_legacy_codecs (za, g_legacy_codecs);
	if (otezip_set_default_method (za, compression_method) != 0) {
		zip_discard (za);
		return 1;
	}

	/* One failed input aborts the whole command: nothing is written */
	int failures = 0;
	for (int i = 0; i < num_files && !failures; i++) {
		const char *filename = files[i];

		/* Open file to read content */
		FILE *fp = fopen (filename, "rb");
		if (!fp) {
			fprintf (stderr, "Cannot open file: %s\n", filename);
			failures++;
			continue;
		}

		/* Get file size */
		fseek (fp, 0, SEEK_END);
		long file_size = ftell (fp);
		fseek (fp, 0, SEEK_SET);

		if (file_size < 0) {
			fprintf (stderr, "Error determining file size: %s\n", filename);
			fclose (fp);
			failures++;
			continue;
		}

		/* Read file content */
		void *buffer = malloc (file_size);
		if (!buffer) {
			fprintf (stderr, "Out of memory for file: %s\n", filename);
			fclose (fp);
			failures++;
			continue;
		}

		if (fread (buffer, 1, file_size, fp) != (size_t)file_size) {
			fprintf (stderr, "Error reading file: %s\n", filename);
			fclose (fp);
			free (buffer);
			failures++;
			continue;
		}
		fclose (fp);

		/* Extract just the base filename */
		const char *base_name = filename;
		const char *slash = strrchr (filename, '/');
		if (slash) {
			base_name = slash + 1;
		}

		/* Create source and add to archive */
		zip_source_t *src = zip_source_buffer (za, buffer, file_size, 1); /* 1 = free buffer when done */
		if (!src) {
			fprintf (stderr, "Failed to create source for file: %s\n", filename);
			free (buffer);
			failures++;
			continue;
		}

		/* Add file to archive */
		zip_int64_t idx = zip_file_add (za, base_name, src, 0);
		if (idx < 0) {
			fprintf (stderr, "Failed to add file to archive: %s\n", filename);
			/* A failed add leaves the source, and its buffer, to us */
			zip_source_free (src);
			failures++;
			continue;
		}

		/* Compression method is already applied via default_method before add.
		 * Avoid changing per-entry method post-facto to prevent header mismatch */

		printf ("Added: %s (%ld bytes)\n", base_name, file_size);
	}

	if (!failures && zip_close (za) == 0) {
		return 0;
	}
	if (!failures) {
		fprintf (stderr, "Failed to write %s\n", path);
	}
	zip_discard (za);
	fprintf (stderr, "No changes written to %s\n", path);
	return 1;
}

/* Normalize a zip entry name into 'out'. Return 0 on success, -1 on invalid path. */
/* Extraction policies */
#define POLICY_REJECT 0 /* default: reject suspicious entries */
#define POLICY_STRIP 1 /* strip leading '..' components */
#define POLICY_ALLOW 2 /* allow unsafe extraction(use with caution) */

static int g_extract_policy = POLICY_REJECT;

/* Only the allow policy writes through symlinks; strip only rewrites '..' */
static int follow_symlinks(void) {
	return g_extract_policy == POLICY_ALLOW;
}

static int sanitize_extract_path(const char *name, char *out, size_t outlen) {
	if (!name || !*name) {
		return -1;
	}
	size_t nlen = strlen (name);
	if (nlen >= (size_t)PATH_MAX) {
		return -1;
	}

	char tmp[PATH_MAX];
	/* Normalize backslashes to forward slashes */
	for (size_t i = 0; i < nlen; ++i) {
		tmp[i] = (name[i] == '\\')? '/': name[i];
	}
	tmp[nlen] = '\0';

	/* Reject absolute paths */
	if (tmp[0] == '/' || tmp[0] == '\\') {
		return -1;
	}
	/* Reject Windows drive absolute like C:/ or C:\ */
	if (nlen >= 2 && ((tmp[1] == ':' && ((tmp[0] >= 'A' && tmp[0] <= 'Z') || (tmp[0] >= 'a' && tmp[0] <= 'z'))))) {
		return -1;
	}

	/* Tokenize and resolve '.' and '..' without touching the filesystem */
	char *segments[PATH_MAX / 2];
	int segc = 0;
	/* Manual tokenization to avoid dependency on strtok_r feature macros */
	char *p = tmp;
	while (*p) {
		/* skip multiple slashes */
		while (*p == '/') {
			p++;
		}
		if (!*p) {
			break;
		}
		char *start = p;
		while (*p && *p != '/') {
			p++;
		}
		/* terminate segment */
		char saved = *p;
		*p = '\0';
		if (strcmp (start, "") == 0 || strcmp (start, ".") == 0) {
			/* skip */
		} else if (strcmp (start, "..") == 0) {
			if (segc == 0) {
				if (g_extract_policy == POLICY_REJECT) {
					return -1;
				} else {
					/* POLICY_STRIP: drop leading .., POLICY_ALLOW: treat as no-op */
				}
			} else {
				segc--;
			}
		} else {
			if (segc < (int) (PATH_MAX / 2)) {
				segments[segc++] = start;
			}
		}
		if (saved == '\0') {
			break;
		}
		/* keep the segment terminated (segments[] points into tmp), move past '/' */
		p++;
	}

	if (segc == 0) {
		return -1; /* empty or only dots */
	}

	/* Build normalized path */
	size_t pos = 0;
	for (int i = 0; i < segc; ++i) {
		size_t need = strlen (segments[i]);
		if (i) {
			if (pos + 1 >= outlen) {
				return -1;
			}
			out[pos++] = '/';
		}
		if (pos + need >= outlen) {
			return -1;
		}
		memcpy (out + pos, segments[i], need);
		pos += need;
	}
	out[pos] = '\0';
	return 0;
}

typedef struct {
#ifdef _WIN32
	HANDLE dirs[PATH_MAX / 2 + 1];
	size_t dir_count;
	char stage[PATH_MAX];
#else
	int dir;
	int staging_dir;
	char stage[64];
#endif
	const char *leaf;
} extract_target;

#ifdef _WIN32
static int windows_component_ok(const char *name) {
	size_t len = strlen (name);
	if (!len || name[len - 1] == '.' || name[len - 1] == ' ' || strpbrk (name, "<>:\"|?*")) {
		return 0;
	}
	for (size_t i = 0; i < len; i++) {
		if ((unsigned char)name[i] < 32) {
			return 0;
		}
	}
	size_t base = strcspn (name, ".");
	while (base && name[base - 1] == ' ') {
		base--;
	}
	if (base == 3 && (!_strnicmp (name, "CON", 3) || !_strnicmp (name, "PRN", 3) ||
		!_strnicmp (name, "AUX", 3) || !_strnicmp (name, "NUL", 3))) {
		return 0;
	}
	if ((base == 6 && !_strnicmp (name, "CONIN$", 6)) ||
		(base == 7 && !_strnicmp (name, "CONOUT$", 7))) {
		return 0;
	}
	return base < 4 || (_strnicmp (name, "COM", 3) && _strnicmp (name, "LPT", 3));
}

/* Holding the handles without delete sharing keeps the checked names stable. */
static int lock_directory(extract_target *target, const char *path, int create) {
	DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
	if (!follow_symlinks ()) {
		flags |= FILE_FLAG_OPEN_REPARSE_POINT;
	}
	HANDLE dir = CreateFileA (path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, flags, NULL);
	if (dir == INVALID_HANDLE_VALUE && create && GetLastError () == ERROR_FILE_NOT_FOUND) {
		if (!CreateDirectoryA (path, NULL) && GetLastError () != ERROR_ALREADY_EXISTS) {
			return -1;
		}
		dir = CreateFileA (path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, flags, NULL);
	}
	if (dir == INVALID_HANDLE_VALUE) {
		return -1;
	}
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle (dir, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
		(!follow_symlinks () && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))) {
		CloseHandle (dir);
		return -1;
	}
	target->dirs[target->dir_count++] = dir;
	return 0;
}

static int open_target(extract_target *target, char *path, int directory) {
	if (lock_directory (target, ".", 0) != 0) {
		return -1;
	}
	char *component = path;
	for (char *sep = strchr (component, '/'); sep; sep = strchr (component, '/')) {
		*sep = '\0';
		int ret = windows_component_ok (component)? lock_directory (target, path, 1): -1;
		*sep = '/';
		if (ret != 0) {
			return -1;
		}
		component = sep + 1;
	}
	if (!windows_component_ok (component)) {
		return -1;
	}
	target->leaf = path;
	return directory? lock_directory (target, path, 1): 0;
}

static int create_staging_file(extract_target *target) {
	const char *path = target->leaf;
	const char *leaf = strrchr (path, '/');
	size_t prefix = leaf? (size_t)(leaf + 1 - path): 0;
	int n = snprintf (target->stage, sizeof (target->stage), "%.*s.otezip-XXXXXX", (int)prefix, path);
	if (n < 0 || (size_t)n >= sizeof (target->stage) ||
		_mktemp_s (target->stage, sizeof (target->stage)) != 0) {
		target->stage[0] = '\0';
		return -1;
	}
	int fd = _open (target->stage, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
	if (fd < 0) {
		target->stage[0] = '\0';
	}
	return fd;
}

static int publish_output(extract_target *target) {
	if (g_force) {
		DWORD attributes = GetFileAttributesA (target->leaf);
		if (attributes == INVALID_FILE_ATTRIBUTES) {
			if (GetLastError () != ERROR_FILE_NOT_FOUND) {
				return -1;
			}
		} else if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) {
			return -1;
		}
	}
	if (!MoveFileExA (target->stage, target->leaf, g_force? MOVEFILE_REPLACE_EXISTING: 0)) {
		return -1;
	}
	target->stage[0] = '\0';
	return 0;
}

static void close_target(extract_target *target) {
	if (*target->stage) {
		(void)DeleteFileA (target->stage);
	}
	while (target->dir_count) {
		CloseHandle (target->dirs[--target->dir_count]);
	}
}

#else

static int open_target(extract_target *target, char *path, int directory) {
	int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
	if (!follow_symlinks ()) {
		flags |= O_NOFOLLOW;
	}
	target->dir = open (".", flags);
	if (target->dir < 0) {
		return -1;
	}

	char *component = path;
	for (;;) {
		char *sep = strchr (component, '/');
		if (!sep && !directory) {
			target->leaf = component;
			return 0;
		}
		if (sep) {
			*sep = '\0';
		}
		int next = openat (target->dir, component, flags);
		if (next < 0 && errno == ENOENT) {
			if (mkdirat (target->dir, component, 0755) == 0 || errno == EEXIST) {
				next = openat (target->dir, component, flags);
			}
		}
		if (sep) {
			*sep = '/';
		}
		if (next < 0) {
			return -1;
		}
		close (target->dir);
		target->dir = next;
		if (!sep) {
			return 0;
		}
		component = sep + 1;
	}
}

static int create_staging_file(extract_target *target) {
	static unsigned sequence;
	for (unsigned attempt = 0; attempt < 128; attempt++) {
		snprintf (target->stage, sizeof (target->stage), ".otezip-%lu-%u", (unsigned long)getpid (), sequence++);
		mode_t mask = umask (0077);
		int created = mkdirat (target->dir, target->stage, 0700);
		int error = errno;
		umask (mask);
		if (!created) {
			target->staging_dir = openat (target->dir, target->stage, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			struct stat st;
			if (target->staging_dir < 0 || fstat (target->staging_dir, &st) != 0 ||
				st.st_uid != geteuid () || (st.st_mode & 077)) {
				if (target->staging_dir >= 0) {
					close (target->staging_dir);
					target->staging_dir = -1;
				}
				target->stage[0] = '\0';
				return -1;
			}
			return openat (target->staging_dir, "data", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		}
		if (error != EEXIST) {
			break;
		}
	}
	target->stage[0] = '\0';
	return -1;
}

static int publish_output(extract_target *target) {
	if (!g_force) {
		return linkat (target->staging_dir, "data", target->dir, target->leaf, 0);
	}
	struct stat st;
	if (fstatat (target->dir, target->leaf, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		if (!S_ISREG (st.st_mode)) {
			return -1;
		}
	} else if (errno != ENOENT) {
		return -1;
	}
	return renameat (target->staging_dir, "data", target->dir, target->leaf);
}

static void close_target(extract_target *target) {
	if (target->staging_dir >= 0) {
		(void)unlinkat (target->staging_dir, "data", 0);
		close (target->staging_dir);
	}
	if (*target->stage) {
		(void)unlinkat (target->dir, target->stage, AT_REMOVEDIR);
	}
	if (target->dir >= 0) {
		close (target->dir);
	}
}
#endif

static int write_all(int fd, const uint8_t *data, size_t size, const char *path) {
	while (size > 0) {
		unsigned int len = (size > UINT_MAX)? UINT_MAX: (unsigned int)size;
		ssize_t n = write (fd, data, len);
		if (n <= 0) {
			if (n < 0 && errno == EINTR) {
				continue;
			}
			fprintf (stderr, "Write error for %s: %s\n", path, strerror (errno));
			return -1;
		}
		data += n;
		size -= (size_t)n;
	}
	return 0;
}

/* Extract entry i (already opened as zf); returns 1 on failure */
static int extract_entry(zip_t *za, zip_uint64_t i, zip_file_t *zf, mode_t allowed_mode) {
	const struct otezip_entry *entry = &((struct otezip_entry *)za->entries)[i]; /* internal */
	const char *raw_name = entry->name;
	char path[PATH_MAX];
	if (sanitize_extract_path (raw_name, path, sizeof (path)) != 0) {
		fprintf (stderr, "Skipping suspicious entry: %s\n", raw_name? raw_name: "(null)");
		return 1;
	}

	size_t len = strlen (raw_name);
	int directory = raw_name[len - 1] == '/';
#ifdef _WIN32
	extract_target target = { 0 };
#else
	extract_target target = { .dir = -1, .staging_dir = -1 };
#endif
	if (open_target (&target, path, directory) != 0) {
		fprintf (stderr, "Cannot open destination for %s\n", path);
		close_target (&target);
		return 1;
	}
	if (directory) {
		close_target (&target);
		return 0;
	}

#ifndef _WIN32
	mode_t mode = (mode_t)((entry->external_attr >> 16) & 0777);
	if (!mode) {
		mode = 0644;
	}
#else
	(void)allowed_mode;
#endif
	int fd = create_staging_file (&target);
	if (fd < 0) {
		fprintf (stderr, "Cannot stage output for %s\n", path);
		close_target (&target);
		return 1;
	}
	/* Stream the entry; decoding and CRC errors surface from zip_fread */
	uint8_t chunk[65536];
	unsigned long total = 0;
	int ok = 1;
	int read_failed = 0;
	for (;;) {
		zip_int64_t n = zip_fread (zf, chunk, sizeof (chunk));
		if (n < 0) {
			fprintf (stderr, "Could not read entry %s\n", path);
			ok = 0;
			read_failed = 1;
			break;
		}
		if (n == 0) {
			break;
		}
		if (write_all (fd, chunk, (size_t)n, path) != 0) {
			ok = 0;
			break;
		}
		total += (unsigned long)n;
	}
#ifndef _WIN32
	if (ok && fchmod (fd, mode & allowed_mode) != 0) {
		ok = 0;
	}
#endif
	if (close (fd) != 0 && ok) {
		fprintf (stderr, "Write error for %s: %s\n", path, strerror (errno));
		ok = 0;
	}
	if (!ok) {
		close_target (&target);
		if (!read_failed) {
			fprintf (stderr, "Failed to fully write %s\n", path);
		}
		return 1;
	}
	if (publish_output (&target) != 0) {
		close_target (&target);
		fprintf (stderr, "Cannot publish %s\n", path);
		return 1;
	}
	close_target (&target);
	printf ("Extracted %s (%lu bytes)\n", path, total);
	return 0;
}

static int extract_all(const char *path) {
	int err = 0;
	zip_t *za = zip_open (path, ZIP_RDONLY, &err);
	if (!za) {
		fprintf (stderr, "Failed to open %s (err=%d)\n", path, err);
		return 1;
	}

	otezip_set_legacy_codecs (za, g_legacy_codecs);
	mode_t allowed_mode = 0777;
#ifndef _WIN32
	mode_t mask = umask (0);
	umask (mask);
	allowed_mode &= ~mask;
#endif
	int failures = 0;
	zip_uint64_t n = zip_get_num_files (za);
	for (zip_uint64_t i = 0; i < n; ++i) {
		zip_file_t *zf = zip_fopen_index (za, i, 0);
		if (!zf) {
			fprintf (stderr, "Could not read entry %llu\n", (unsigned long long)i);
			failures++;
			continue;
		}
		failures += extract_entry (za, i, zf, allowed_mode);
		zip_fclose (zf);
	}

	zip_close (za);
	return failures? 1: 0;
}

/* Each gzip member has its own decoder and validated trailer. */
static int inflate_to_file(const uint8_t *input, size_t input_size, FILE *fout, size_t *out_size) {
	uint8_t chunk[65536];
	size_t pos = 0;
	size_t total = 0;
	int gzip = input_size >= 2 && input[0] == 0x1f && input[1] == 0x8b;
	do {
		z_stream strm = { 0 };
		strm.next_in = input + pos;
		if (otezip_inflateInit2 (&strm, gzip? MAX_WBITS + 16: MAX_WBITS) != Z_OK) {
			return -1;
		}
		int ret;
		do {
			size_t left = input_size - (size_t)(strm.next_in - input);
			strm.avail_in = UINT_CLAMP (left);
			strm.next_out = chunk;
			strm.avail_out = sizeof (chunk);
			const uint8_t *before = strm.next_in;
			ret = otezip_inflate (&strm, left > UINT_MAX? Z_NO_FLUSH: Z_FINISH);
			size_t have = sizeof (chunk) - strm.avail_out;
			if ((ret != Z_OK && ret != Z_BUF_ERROR && ret != Z_STREAM_END) ||
				(ret != Z_STREAM_END && !have && strm.next_in == before) || have > SIZE_MAX - total ||
				(have && fwrite (chunk, 1, have, fout) != have)) {
				otezip_inflateEnd (&strm);
				fprintf (stderr, "Invalid compressed data or output write failed\n");
				return -1;
			}
			total += have;
		} while (ret != Z_STREAM_END);
		pos = (size_t)(strm.next_in - input);
		otezip_inflateEnd (&strm);
	} while (gzip && pos < input_size);
	if (pos != input_size) {
		fprintf (stderr, "Unexpected bytes after the zlib stream\n");
		return -1;
	}
	*out_size = total;
	return 0;
}

/* Deflate (compress) a buffer with gzip framing.
 * Returns a malloc'd buffer on success (caller frees), NULL on failure.
 * Sets *out_size to the compressed size on success. */
static uint8_t *deflate_to_gzip(const uint8_t *input_data, size_t input_size, size_t *out_size) {
	z_stream strm;
	memset (&strm, 0, sizeof (strm));

	if (otezip_deflateInit2 (&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
		fprintf (stderr, "deflateInit2 failed\n");
		return NULL;
	}

	size_t alloc = input_size + (input_size / 8) + 128;
	if (alloc < 256) {
		alloc = 256;
	}
	uint8_t *buf = (uint8_t *)malloc (alloc);
	if (!buf) {
		fprintf (stderr, "Out of memory for output buffer\n");
		otezip_deflateEnd (&strm);
		return NULL;
	}

	strm.next_in = (uint8_t *)input_data;
	strm.avail_in = UINT_CLAMP (input_size);
	strm.next_out = buf;
	strm.avail_out = UINT_CLAMP (alloc);

	int ret = otezip_deflate (&strm, Z_FINISH);
	*out_size = (size_t)(strm.next_out - buf);
	otezip_deflateEnd (&strm);
	if (ret != Z_STREAM_END) {
		fprintf (stderr, "deflate failed: %d\n", ret);
		free (buf);
		return NULL;
	}
	return buf;
}

/* Output written beside its destination and renamed over it only after every
 * byte and the close succeed, so a failure leaves an existing file intact. */
typedef struct {
	char stage[PATH_MAX];
	FILE *fp;
} staged_output;

static FILE *stage_open(staged_output *out, const char *path) {
	const char *slash = strrchr (path, '/');
#ifdef _WIN32
	const char *bslash = strrchr (path, '\\');
	if (bslash > slash) {
		slash = bslash;
	}
#endif
	size_t dir = slash? (size_t)(slash + 1 - path): 0;
	int n = snprintf (out->stage, sizeof (out->stage), "%.*s.otezip-XXXXXX", (int)dir, path);
	out->fp = NULL;
	if (n < 0 || (size_t)n >= sizeof (out->stage)) {
		return NULL;
	}
#ifdef _WIN32
	int fd = _mktemp_s (out->stage, sizeof (out->stage)) == 0
		? _open (out->stage, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE)
		: -1;
	if (fd >= 0 && !(out->fp = _fdopen (fd, "wb"))) {
		_close (fd);
	}
#else
	int fd = mkstemp (out->stage);
	if (fd >= 0) {
		/* Match the mode fopen would have given a new file */
		mode_t mask = umask (0);
		umask (mask);
		if (fchmod (fd, 0666 & ~mask) != 0 || !(out->fp = fdopen (fd, "wb"))) {
			close (fd);
		}
	}
#endif
	if (!out->fp && fd >= 0) {
		remove (out->stage);
	}
	return out->fp;
}

/* Closes the staged file and publishes it when ok; otherwise removes it. */
static int stage_finish(staged_output *out, const char *path, int ok) {
	if (fclose (out->fp) != 0) {
		ok = 0;
	}
#ifdef _WIN32
	ok = ok && MoveFileExA (out->stage, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
	ok = ok && rename (out->stage, path) == 0;
#endif
	if (!ok) {
		remove (out->stage);
	}
	return ok? 0: -1;
}

/* Decompress a gzip file (gunzip mode) */
static int gunzip_file(const char *input_path, const char *output_path) {
	FILE *fin = fopen (input_path, "rb");
	if (!fin) {
		fprintf (stderr, "Cannot open input file: %s\n", input_path);
		return 1;
	}

	fseek (fin, 0, SEEK_END);
	long fsize = ftell (fin);
	fseek (fin, 0, SEEK_SET);

	if (fsize <= 0) {
		fprintf (stderr, "Invalid input file size\n");
		fclose (fin);
		return 1;
	}
	size_t input_size = (size_t)fsize;

	uint8_t *input_data = (uint8_t *)malloc (input_size);
	if (!input_data) {
		fprintf (stderr, "Out of memory\n");
		fclose (fin);
		return 1;
	}

	if (fread (input_data, 1, input_size, fin) != input_size) {
		fprintf (stderr, "Failed to read input file\n");
		free (input_data);
		fclose (fin);
		return 1;
	}
	fclose (fin);

	staged_output out;
	if (!stage_open (&out, output_path)) {
		fprintf (stderr, "Cannot create output file: %s\n", output_path);
		free (input_data);
		return 1;
	}

	size_t output_size = 0;
	int ret = inflate_to_file (input_data, input_size, out.fp, &output_size);
	free (input_data);
	if (stage_finish (&out, output_path, ret == 0) != 0) {
		if (ret == 0) {
			fprintf (stderr, "Failed to write output file: %s\n", output_path);
		}
		return 1;
	}
	printf ("Decompressed %s -> %s (%ld -> %lu bytes)\n",
		input_path, output_path, fsize, (unsigned long)output_size);
	return 0;
}

/* Compress a file with gzip */
static int gzip_file(const char *input_path, const char *output_path) {
	FILE *fin = fopen (input_path, "rb");
	if (!fin) {
		fprintf (stderr, "Cannot open input file: %s\n", input_path);
		return 1;
	}

	fseek (fin, 0, SEEK_END);
	long fsize = ftell (fin);
	fseek (fin, 0, SEEK_SET);

	if (fsize < 0) {
		fprintf (stderr, "Invalid input file size\n");
		fclose (fin);
		return 1;
	}
	size_t input_size = (size_t)fsize;

	uint8_t *input_data = NULL;
	if (input_size > 0) {
		input_data = (uint8_t *)malloc (input_size);
		if (!input_data) {
			fprintf (stderr, "Out of memory\n");
			fclose (fin);
			return 1;
		}
		if (fread (input_data, 1, input_size, fin) != input_size) {
			fprintf (stderr, "Failed to read input file\n");
			free (input_data);
			fclose (fin);
			return 1;
		}
	}
	fclose (fin);

	size_t output_size = 0;
	uint8_t *output_data = deflate_to_gzip (input_data, input_size, &output_size);
	free (input_data);
	if (!output_data) {
		return 1;
	}

	staged_output out;
	if (!stage_open (&out, output_path)) {
		fprintf (stderr, "Cannot create output file: %s\n", output_path);
		free (output_data);
		return 1;
	}
	int written = fwrite (output_data, 1, output_size, out.fp) == output_size;
	free (output_data);
	if (stage_finish (&out, output_path, written) != 0) {
		fprintf (stderr, "Failed to write output file: %s\n", output_path);
		return 1;
	}
	printf ("Compressed %s -> %s (%ld -> %lu bytes)\n",
		input_path, output_path, fsize, (unsigned long)output_size);
	return 0;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		usage ();
		return 1;
	}

	if (strcmp (argv[1], "-v") == 0) {
		printf ("otezip version %s\n", OTEZIP_VERSION);
		return 0;
	}

	/* Treat -h/--help as a successful request for usage information */
	if (strcmp (argv[1], "-h") == 0 || strcmp (argv[1], "--help") == 0) {
		usage ();
		return 0;
	}

	/* Handle gzip/gunzip modes early - they only need input file */
	if (strcmp (argv[1], "-d") == 0) {
		/* Decompress (gunzip) mode */
		if (argc < 3) {
			fprintf (stderr, "Error: No input file specified for decompression\n");
			usage ();
			return 1;
		}
		const char *input_path = argv[2];
		char output_path[PATH_MAX];
		if (argc >= 4) {
			strncpy (output_path, argv[3], sizeof (output_path) - 1);
			output_path[sizeof (output_path) - 1] = '\0';
		} else {
			/* Remove .gz extension if present, else add .out */
			size_t len = strlen (input_path);
			if (len > 3 && strcmp (input_path + len - 3, ".gz") == 0) {
				snprintf (output_path, sizeof (output_path), "%.*s", (int) (len - 3), input_path);
			} else {
				snprintf (output_path, sizeof (output_path), "%s.out", input_path);
			}
		}
		return gunzip_file (input_path, output_path);
	}

	if (strcmp (argv[1], "-g") == 0) {
		/* Compress (gzip) mode */
		if (argc < 3) {
			fprintf (stderr, "Error: No input file specified for compression\n");
			usage ();
			return 1;
		}
		const char *input_path = argv[2];
		char output_path[PATH_MAX];
		if (argc >= 4) {
			strncpy (output_path, argv[3], sizeof (output_path) - 1);
			output_path[sizeof (output_path) - 1] = '\0';
		} else {
			snprintf (output_path, sizeof (output_path), "%s.gz", input_path);
		}
		return gzip_file (input_path, output_path);
	}

	if (argc < 3) {
		usage ();
		return 1;
	}

	int mode_list = 0, mode_extract = 0, mode_create = 0, mode_append = 0;

	/* Set default compression method based on available algorithms */
	int compression_method = 0; /* Default to store */
#if OTEZIP_ENABLE_DEFLATE
	compression_method = OTEZIP_METHOD_DEFLATE; /* Default to deflate if available */
#endif

	if (strcmp (argv[1], "-l") == 0) {
		mode_list = 1;
	} else if (strcmp (argv[1], "-x") == 0) {
		mode_extract = 1;
	} else if (strcmp (argv[1], "-c") == 0) {
		mode_create = 1;
	} else if (strcmp (argv[1], "-a") == 0) {
		mode_append = 1;
	} else {
		usage ();
		return 1;
	}

	const char *zip_path = argv[2];

	/* Parse options and collect file arguments in a single pass, so options
	 * may appear anywhere after the archive name. "--" ends option parsing. */
	char **files_to_add = (char **)calloc (argc, sizeof (char *));
	int num_files = 0;
	if (!files_to_add) {
		fprintf (stderr, "Error: out of memory\n");
		return 1;
	}
	int i;
	int only_files = 0;
	for (i = 3; i < argc; i++) {
		const char *arg = argv[i];
		if (only_files || arg[0] != '-' || arg[1] == '\0') {
			files_to_add[num_files++] = argv[i];
			continue;
		}
		if (strcmp (arg, "--") == 0) {
			only_files = 1;
		} else if (strncmp (arg, "-z", 2) == 0) {
			/* -z <method> or -z<method> */
			const char *name = arg + 2;
			if (*name == '\0') {
				if (i + 1 >= argc) {
					fprintf (stderr, "Error: -z requires a method argument\n");
					free (files_to_add);
					return 1;
				}
				name = argv[++i];
			}
			int method = otezip_method_from_string (name);
			if (method == -1) {
				fprintf (stderr, "Error: unknown compression method '%s'\n", name);
				free (files_to_add);
				return 1;
			}
			compression_method = method;
		} else if (strncmp (arg, "-P", 2) == 0 || strncmp (arg, "--policy=", 9) == 0) {
			/* -P<policy>, -P <policy> or --policy=<policy> */
			const char *val = (arg[1] == 'P')? arg + 2: arg + 9;
			if (*val == '\0' && arg[1] == 'P' && i + 1 < argc) {
				val = argv[++i];
			}
			if (strcmp (val, "reject") == 0 || strcmp (val, "0") == 0) {
				g_extract_policy = POLICY_REJECT;
			} else if (strcmp (val, "strip") == 0 || strcmp (val, "1") == 0) {
				g_extract_policy = POLICY_STRIP;
			} else if (strcmp (val, "allow") == 0 || strcmp (val, "2") == 0) {
				g_extract_policy = POLICY_ALLOW;
			} else {
				fprintf (stderr, "Unknown policy: %s\n", val);
				free (files_to_add);
				return 1;
			}
		} else if (strcmp (arg, "--legacy-codecs") == 0) {
			g_legacy_codecs = 1;
		} else if (strcmp (arg, "--verify-crc") == 0) {
			/* enable strict CRC verification in the mzip backend */
			otezip_verify_crc = 1;
		} else if (strcmp (arg, "--no-verify-crc") == 0) {
			otezip_verify_crc = 0;
		} else if (strcmp (arg, "--ignore-zipbomb") == 0) {
			/* explicit, dangerous override: allow archives that claim huge
			 * uncompressed sizes. This bypasses internal safety checks. */
			otezip_ignore_zipbomb = 1;
		} else if (strcmp (arg, "-f") == 0 || strcmp (arg, "--force") == 0) {
			/* allow overwriting existing files */
			g_force = 1;
		} else {
			fprintf (stderr, "Error: unknown option '%s'\n", arg);
			free (files_to_add);
			return 1;
		}
	}

	if ((mode_list || mode_extract) && num_files > 0) {
		fprintf (stderr, "Error: unexpected argument '%s'\n", files_to_add[0]);
		free (files_to_add);
		return 1;
	}

	if ((mode_create || mode_append) && !otezip_method_is_supported (compression_method, g_legacy_codecs)) {
		fprintf (stderr, "Compression method requires --legacy-codecs\n");
		free (files_to_add);
		return 1;
	}
	int ret = 1;
	if (mode_list) {
		ret = list_files (zip_path);
	} else if (mode_extract) {
		ret = extract_all (zip_path);
	} else if (mode_create || mode_append) {
		if (num_files == 0) {
			fprintf (stderr, "Error: No files specified to %s.\n", mode_create? "create archive with": "add to archive");
			usage ();
		} else {
			ret = create_or_add_files (zip_path, files_to_add, num_files, mode_create, compression_method);
		}
	}
	free (files_to_add);
	return ret;
}
