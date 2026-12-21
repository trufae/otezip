/* otezip.c – Minimalistic libzip subset replacement implementation
 * Version: 0.2 (2025-07-27)
 *
 * Implementation file for the otezip library providing a tiny subset of the libzip API.
 *
 * License: MIT / 0-BSD – do whatever you want; attribution appreciated.
 */

#define _GNU_SOURCE
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#define OTEZIP_IMPLEMENTATION

/* Older MinGW headers hide the file APIs used for atomic append. */
#if defined(__MINGW32__) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0600
#endif

/* Suppress MSVC deprecation warnings for POSIX functions on Windows */
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <limits.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>

#if defined(_WIN32) || defined(_WIN64)
#include <io.h>
#include <direct.h>
#include <windows.h>
#include <aclapi.h>
#define unlink _unlink
#define otezip_seek _fseeki64
#define otezip_tell _ftelli64
#else
#include <unistd.h>
#ifdef __APPLE__
#include <copyfile.h>
#include <sys/acl.h>
#elif defined(__linux__)
#include <sys/xattr.h>
#endif
#if !defined(__wasi__)
#include <sys/file.h>
#endif
#define otezip_seek fseeko
#define otezip_tell ftello
#endif

/* Cut the file at the current stream position */
static int otezip_truncate_here(FILE *fp) {
	int64_t pos = otezip_tell (fp);
	if (pos < 0 || fflush (fp) != 0) {
		return -1;
	}
#if defined(_WIN32) || defined(_WIN64)
	return _chsize_s (_fileno (fp), (__int64)pos) == 0? 0: -1;
#else
	return ftruncate (fileno (fp), (off_t)pos);
#endif
}

#include "../include/otezip/zip.h"
#include "../include/otezip/zstream.h"
#include "time.inc.c"

#if defined(_WIN32) || defined(_WIN64)
/* Ensure we have thread-safe fallback for localtime on Windows builds */
#include <time.h>
#endif

#include "crc32.inc.c"
/* Include compression algorithms based on config */

/* Pull in deflate implementation */
#define MDEFLATE_IMPLEMENTATION
#include "deflate.inc.c"

#if OTEZIP_ENABLE_ZSTD
#include "zstd.inc.c"
#endif
#if OTEZIP_ENABLE_LZFSE
#include "lzfse-legacy.inc.c"
#endif
#if OTEZIP_ENABLE_LZMA
#include "lzma.inc.c"
#endif

/* Local/central directory signatures */
#define OTEZIP_SIG_LFH 0x04034b50u
#define OTEZIP_SIG_CDH 0x02014b50u
#define OTEZIP_SIG_EOCD 0x06054b50u
#define OTEZIP_SIG_EOCD64 0x06064b50u
#define OTEZIP_SIG_LOCATOR64 0x07064b50u

/* Safety limits for parsing ZIP fields to avoid integer overflows and
 * excessive allocations. These limits apply to filename/extra/comment
 * fields and to compressed/uncompressed sizes used by this library.
 */
#define OTEZIP_MAX_FIELD_LEN (64u * 1024u - 1u) /* 64 KiB - 1 to fit 16-bit lengths (65535) */
#define OTEZIP_MAX_DIRECTORY (128ULL * 1024ULL * 1024ULL)
#define OTEZIP_MAX_METADATA (64ULL * 1024ULL * 1024ULL)
#define OTEZIP_MAX_BUFFERED (64ULL * 1024ULL * 1024ULL)
#define OTEZIP_MAX_OUTPUT (8ULL * 1024ULL * 1024ULL * 1024ULL)
#define OTEZIP_INPUT_CHUNK 65536u
#define OTEZIP_MAX_PAYLOAD (2ULL * 1024ULL * 1024ULL * 1024ULL) /* 2 GiB */

/* Forward declarations of helper functions */
static uint32_t otezip_write_header(FILE *fp, const struct otezip_entry *e, int central);
static int otezip_write_end_of_central_directory(FILE *fp, uint64_t num_entries, uint32_t central_dir_size, uint64_t central_dir_offset);
static int otezip_finalize_archive(zip_t *za);

/* Global flag: when non-zero, verify CRC32 on extraction and fail on mismatch. */
int otezip_verify_crc = 1;

/* Defaults for expansion protection: allow up to 1000x expansion plus 1 MiB slack.
 * These are conservative defaults to prevent OOM from malicious archives while
 * allowing reasonable compression ratios for typical files. The CLI utility
 * can set `otezip_ignore_zipbomb` to bypass these checks when the user explicitly
 * requests so (see main.c flag). */
uint64_t otezip_max_expansion_ratio = 1000ULL;
uint64_t otezip_max_expansion_slack = 1024ULL * 1024ULL; /* 1 MiB */
int otezip_ignore_zipbomb = 0;

/* helper: little-endian readers/writers (ZIP format is little-endian) */

static uint16_t otezip_rd16(const uint8_t *p) {
	return (uint16_t) (p[0] | (p[1] << 8));
}
static uint32_t otezip_rd32(const uint8_t *p) {
	return (uint32_t) ((unsigned int)p[0] | ((unsigned int)p[1] << 8) |
		((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24));
}

static void otezip_wr16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t) (v & 0xFF);
	p[1] = (uint8_t) ((v >> 8) & 0xFF);
}
static void otezip_wr32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t) (v & 0xFF);
	p[1] = (uint8_t) ((v >> 8) & 0xFF);
	p[2] = (uint8_t) ((v >> 16) & 0xFF);
	p[3] = (uint8_t) ((v >> 24) & 0xFF);
}

#if OTEZIP_ENABLE_LZFSE
#include "lzfse.inc.c"
#endif

/* ----  internal helpers  ---- */

/* Return codes for error handling */
#define OTEZIP_ERR_READ -1 /* File read/seek error */
#define OTEZIP_ERR_INCONS -2 /* Archive structure inconsistent */

typedef struct otezip_input {
	FILE *fp;
	zip_source_t *source;
	struct otezip_append *append;
	uint64_t size;
	size_t refs;
	size_t entry_capacity;
	uint64_t entry_metadata;
	otezip_limits limits;
	uint64_t output_used;
	uint64_t buffer_used;
	int opened_entry;
	int verify_crc;
	int legacy_codecs;
} otezip_input;

#include "append.inc.c"

#if OTEZIP_ENABLE_BROTLI
#include "brotli.inc.c"
#endif

static void otezip_input_init(otezip_input *input) {
	input->refs = 1;
	input->verify_crc = otezip_verify_crc;
	input->limits.max_buffered_bytes = OTEZIP_MAX_BUFFERED;
	input->limits.max_total_output = otezip_ignore_zipbomb? UINT64_MAX: OTEZIP_MAX_OUTPUT;
	input->limits.max_expansion_ratio = otezip_max_expansion_ratio;
	input->limits.max_expansion_slack = otezip_ignore_zipbomb? UINT64_MAX: otezip_max_expansion_slack;
}

static int otezip_input_close(otezip_input *input) {
	if (--input->refs) {
		return 0;
	}
	int ret = input->fp? fclose (input->fp): 0;
	otezip_append_free (input->append);
	zip_source_free (input->source);
	free (input);
	return ret;
}

static int otezip_read_at(const otezip_input *input, uint64_t offset, void *dst, size_t n) {
	if (offset > input->size || n > input->size - offset) {
		return -1;
	}
	if (!n) {
		return 0;
	}
	if (input->source) {
		memcpy (dst, (const uint8_t *)input->source->buf + (size_t)offset, n);
		return 0;
	}
	if (otezip_seek (input->fp, (int64_t)offset, SEEK_SET) != 0) {
		return -1;
	}
	return fread (dst, 1, n, input->fp) == n? 0: -1;
}

static int otezip_read_payload(const otezip_input *input, uint64_t offset, void *dst, size_t n) {
#if defined(_WIN32) || defined(__wasi__)
	return otezip_read_at (input, offset, dst, n);
#else
	if (input->source) {
		return otezip_read_at (input, offset, dst, n);
	}
	if (offset > input->size || n > input->size - offset) {
		return -1;
	}
	uint8_t *p = (uint8_t *)dst;
	while (n) {
		size_t want = n > 1024u * 1024u? 1024u * 1024u: n;
		ssize_t got = pread (fileno (input->fp), p, want, (off_t)offset);
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got <= 0) {
			return -1;
		}
		p += got;
		offset += (uint64_t)got;
		n -= (size_t)got;
	}
	return 0;
#endif
}

/* Accept a single-disk ZIP64 end record with a bounded directory.
 * The locator may fall outside the comment search window. */
static int otezip_read_eocd64(const otezip_input *input, uint64_t pos,
		uint64_t *entries, uint32_t *size, uint64_t *offset) {
	uint8_t locator[20], record[56];
	if (pos < sizeof (locator) + sizeof (record) ||
		otezip_read_at (input, pos - sizeof (locator), locator, sizeof (locator)) ||
		otezip_rd32 (locator) != OTEZIP_SIG_LOCATOR64 ||
		otezip_rd32 (locator + 4) || otezip_rd32 (locator + 16) != 1) {
		return -1;
	}
	uint64_t start = otezip_read_le64 (locator + 8);
	if (start > pos - sizeof (locator) - sizeof (record) ||
		otezip_read_at (input, start, record, sizeof (record)) ||
		otezip_rd32 (record) != OTEZIP_SIG_EOCD64 ||
		otezip_read_le64 (record + 4) != pos - sizeof (locator) - start - 12 ||
		otezip_rd32 (record + 16) || otezip_rd32 (record + 20)) {
		return -1;
	}
	uint64_t count = otezip_read_le64 (record + 32);
	uint64_t len = otezip_read_le64 (record + 40);
	uint64_t ofs = otezip_read_le64 (record + 48);
	if (otezip_read_le64 (record + 24) != count ||
		(*entries != UINT16_MAX && *entries != count) ||
		(*size != UINT32_MAX && *size != len) ||
		(*offset != UINT32_MAX && *offset != ofs) ||
		len > OTEZIP_MAX_DIRECTORY || ofs > start || len != start - ofs) {
		return -1;
	}
	*entries = count;
	*size = (uint32_t)len;
	*offset = ofs;
	return 0;
}

/* Require the ZIP comment to end at EOF. */
static int otezip_find_eocd(const otezip_input *input, size_t *cd_size, uint64_t *cd_ofs, uint64_t *total_entries) {
	uint8_t buf[UINT16_MAX + 22u];
	size_t len = input->size < sizeof (buf)? (size_t)input->size: sizeof (buf);
	uint64_t base = input->size - len;
	if (len < 22) {
		return OTEZIP_ERR_INCONS;
	}
	if (otezip_read_at (input, base, buf, len) != 0) {
		return OTEZIP_ERR_READ;
	}
	for (size_t i = len - 22; i != SIZE_MAX; i--) {
		const uint8_t *h = buf + i;
		if (otezip_rd32 (h) != OTEZIP_SIG_EOCD || otezip_rd16 (h + 20) != len - i - 22 ||
			otezip_rd16 (h + 4) || otezip_rd16 (h + 6)) {
			continue;
		}
		uint64_t entries = otezip_rd16 (h + 10);
		uint32_t size = otezip_rd32 (h + 12);
		uint64_t offset = otezip_rd32 (h + 16);
		if (otezip_rd16 (h + 8) != entries) {
			continue;
		}
		/* Exactly 65535 entries is also a valid classic ZIP. */
		if (offset == UINT32_MAX || size == UINT32_MAX || (uint64_t)offset + size != base + i) {
			if (otezip_read_eocd64 (input, base + i, &entries, &size, &offset)) {
				continue;
			}
		}
		if ((!entries && size) || entries > size / 46u) {
			continue;
		}
		if (entries) {
			uint8_t sig[4];
			if (otezip_read_at (input, offset, sig, sizeof (sig)) != 0 ||
				otezip_rd32 (sig) != OTEZIP_SIG_CDH) {
				continue;
			}
		}
		*total_entries = entries;
		*cd_size = size;
		*cd_ofs = offset;
		return 0;
	}
	return OTEZIP_ERR_INCONS;
}

#define OTEZIP_FLAG_DESCRIPTOR 0x0008u
#define OTEZIP_UNSUPPORTED_FLAGS (0x0001u | 0x0020u | 0x0040u | 0x2000u)

/* Method 99 also identifies AES. Reject its extra field even if the
 * encryption flag is missing. */
static int otezip_read_extra(const otezip_input *input, uint64_t pos, size_t size,
		struct otezip_entry *e, int central) {
	int need_offset = central && e->local_hdr_ofs == UINT32_MAX;
	int need_size = e->uncomp_size == UINT32_MAX;
	int need_comp = e->comp_size == UINT32_MAX;
	size_t required = 8u * (need_size + need_comp + need_offset);
	int found = 0;
	while (size) {
		uint8_t h[4];
		if (size < sizeof (h)) {
			return OTEZIP_ERR_INCONS;
		}
		if (otezip_read_at (input, pos, h, sizeof (h)) != 0) {
			return OTEZIP_ERR_READ;
		}
		size_t field = sizeof (h) + otezip_rd16 (h + 2);
		uint16_t tag = otezip_rd16 (h);
		if ((tag == 0x9901 && e->method == OTEZIP_METHOD_APPLE_LZFSE) || field > size) {
			return OTEZIP_ERR_INCONS;
		}
		if (tag == 1 && required) {
			uint8_t value[24];
			if (found || field < sizeof (h) + required) {
				return OTEZIP_ERR_INCONS;
			}
			if (otezip_read_at (input, pos + sizeof (h), value, required)) {
				return OTEZIP_ERR_READ;
			}
			/* ZIP64 fields occur in this order only for saturated fields. */
			const uint8_t *v = value;
			if (need_size) {
				e->uncomp_size = otezip_read_le64 (v);
				v += 8;
			}
			if (need_comp) {
				e->comp_size = otezip_read_le64 (v);
				v += 8;
			}
			if (need_offset) {
				e->local_hdr_ofs = otezip_read_le64 (v);
			}
			found = 1;
		}
		pos += field;
		size -= field;
	}
	return required && !found? OTEZIP_ERR_INCONS: 0;
}

static int otezip_matches_sizes(const uint8_t *fields, const struct otezip_entry *e, int wide) {
	if (wide) {
		return otezip_rd32 (fields) == e->crc32 && otezip_read_le64 (fields + 4) == e->comp_size &&
			otezip_read_le64 (fields + 12) == e->uncomp_size;
	}
	return otezip_rd32 (fields) == e->crc32 && otezip_rd32 (fields + 4) == e->comp_size &&
		otezip_rd32 (fields + 8) == e->uncomp_size;
}

static int otezip_local_range(const otezip_input *input, uint64_t cd_ofs, uint16_t flags,
		uint16_t name_len, struct otezip_entry *e) {
	uint8_t h[30];
	uint64_t start = e->local_hdr_ofs;
	if (start > cd_ofs || sizeof (h) > cd_ofs - start) {
		return OTEZIP_ERR_INCONS;
	}
	if (otezip_read_at (input, start, h, sizeof (h)) != 0) {
		return OTEZIP_ERR_READ;
	}
	if (otezip_rd32 (h) != OTEZIP_SIG_LFH || otezip_rd16 (h + 6) != flags ||
		otezip_rd16 (h + 8) != e->method || otezip_rd16 (h + 26) != name_len) {
		return OTEZIP_ERR_INCONS;
	}
	uint64_t data = start + sizeof (h) + name_len + otezip_rd16 (h + 28);
	if (data > cd_ofs || e->comp_size > cd_ofs - data || (e->method == OTEZIP_METHOD_STORE && e->comp_size != e->uncomp_size)) {
		return OTEZIP_ERR_INCONS;
	}
	uint64_t end = data + e->comp_size;
	struct otezip_entry local = *e;
	local.comp_size = otezip_rd32 (h + 18);
	local.uncomp_size = otezip_rd32 (h + 22);
	int wide = local.comp_size == UINT32_MAX || local.uncomp_size == UINT32_MAX;
	if (wide || e->method == OTEZIP_METHOD_APPLE_LZFSE) {
		int ret = otezip_read_extra (input, start + sizeof (h) + name_len, otezip_rd16 (h + 28), &local, 0);
		if (ret != 0) {
			return ret;
		}
	}

	uint8_t name[256];
	for (size_t i = 0; i < name_len;) {
		size_t n = name_len - i;
		if (n > sizeof (name)) {
			n = sizeof (name);
		}
		if (otezip_read_at (input, start + sizeof (h) + i, name, n) != 0) {
			return OTEZIP_ERR_READ;
		}
		if (memcmp (name, e->name + i, n) != 0) {
			return OTEZIP_ERR_INCONS;
		}
		i += n;
	}

	if (flags & OTEZIP_FLAG_DESCRIPTOR) {
		uint8_t dd[24];
		wide = wide || e->comp_size >= UINT32_MAX || e->uncomp_size >= UINT32_MAX;
		size_t len = wide? 20: 12;
		size_t n = cd_ofs - end < sizeof (dd)? (size_t)(cd_ofs - end): sizeof (dd);
		if (n < len) {
			return OTEZIP_ERR_INCONS;
		}
		if (otezip_read_at (input, end, dd, n) != 0) {
			return OTEZIP_ERR_READ;
		}
		if (n >= len + 4 && otezip_rd32 (dd) == 0x08074b50u && otezip_matches_sizes (dd + 4, e, wide)) {
			end += len + 4;
		} else if (otezip_matches_sizes (dd, e, wide)) {
			end += len;
		} else {
			return OTEZIP_ERR_INCONS;
		}
	} else if (otezip_rd32 (h + 14) != e->crc32 || local.comp_size != e->comp_size ||
			local.uncomp_size != e->uncomp_size) {
		return OTEZIP_ERR_INCONS;
	}
	e->data_ofs = data;
	e->end_ofs = end;
	return 0;
}

typedef struct {
	uint64_t start;
	uint64_t end;
} otezip_span;

static int otezip_span_cmp(const void *a, const void *b) {
	const otezip_span *x = (const otezip_span *)a;
	const otezip_span *y = (const otezip_span *)b;
	return (x->start > y->start) - (x->start < y->start);
}

/* Check complete local-record ranges, regardless of the resource policy. */
static int otezip_check_overlap(const zip_t *za) {
	if (za->n_entries < 2) {
		return 0;
	}
	otezip_span *spans = (otezip_span *)malloc (za->n_entries * sizeof (otezip_span));
	if (!spans) {
		return OTEZIP_ERR_READ;
	}
	zip_uint64_t i;
	for (i = 0; i < za->n_entries; i++) {
		spans[i].start = za->entries[i].local_hdr_ofs;
		spans[i].end = za->entries[i].end_ofs;
	}
	qsort (spans, za->n_entries, sizeof (otezip_span), otezip_span_cmp);
	int ret = 0;
	for (i = 1; i < za->n_entries; i++) {
		if (spans[i].start < spans[i - 1].end) {
			ret = OTEZIP_ERR_INCONS;
			break;
		}
	}
	free (spans);
	return ret;
}

/* Parse the central directory; *cd_ofs_out gets its offset, where appended
 * entries must start */
static int otezip_load_central(zip_t *za, uint64_t *cd_ofs_out) {
	size_t cd_size;
	uint64_t cd_ofs;
	uint64_t n_entries;
	int ret = otezip_find_eocd (za->input, &cd_size, &cd_ofs, &n_entries);
	if (ret != 0) {
		return ret;
	}
	if (cd_size > OTEZIP_MAX_DIRECTORY || n_entries > OTEZIP_MAX_METADATA / sizeof (*za->entries)) {
		return OTEZIP_ERR_INCONS;
	}
	*cd_ofs_out = cd_ofs;
	if (!n_entries) {
		return 0;
	}

	za->entries = (struct otezip_entry *)calloc (n_entries, sizeof (*za->entries));
	if (!za->entries) {
		return OTEZIP_ERR_READ;
	}
	za->n_entries = n_entries;
	uint64_t metadata = (uint64_t)n_entries * sizeof (*za->entries);
	uint64_t pos = cd_ofs;
	uint64_t end = pos + cd_size;
	for (size_t i = 0; i < n_entries; i++) {
		uint8_t h[46];
		if (end - pos < sizeof (h)) {
			return OTEZIP_ERR_INCONS;
		}
		if (otezip_read_at (za->input, pos, h, sizeof (h)) != 0) {
			return OTEZIP_ERR_READ;
		}
		uint16_t flags = otezip_rd16 (h + 8);
		uint16_t filename_len = otezip_rd16 (h + 28);
		size_t entry_size = sizeof (h) + (size_t)filename_len + otezip_rd16 (h + 30) + otezip_rd16 (h + 32);
		metadata += (uint64_t)filename_len + 1u;
		if (otezip_rd32 (h) != OTEZIP_SIG_CDH || (flags & OTEZIP_UNSUPPORTED_FLAGS) ||
			otezip_rd16 (h + 34) || !filename_len || entry_size > end - pos ||
			metadata > OTEZIP_MAX_METADATA) {
			return OTEZIP_ERR_INCONS;
		}

		struct otezip_entry *e = &za->entries[i];
		e->flags = flags;
		e->method = otezip_rd16 (h + 10);
		e->file_time = otezip_rd16 (h + 12);
		e->file_date = otezip_rd16 (h + 14);
		e->crc32 = otezip_rd32 (h + 16);
		e->comp_size = otezip_rd32 (h + 20);
		e->uncomp_size = otezip_rd32 (h + 24);
		e->local_hdr_ofs = otezip_rd32 (h + 42);
		e->external_attr = otezip_rd32 (h + 38);

		if (e->method == OTEZIP_METHOD_APPLE_LZFSE || e->local_hdr_ofs == UINT32_MAX ||
			e->comp_size == UINT32_MAX || e->uncomp_size == UINT32_MAX) {
			ret = otezip_read_extra (za->input, pos + sizeof (h) + filename_len, otezip_rd16 (h + 30), e, 1);
			if (ret != 0) {
				return ret;
			}
		}
		if (e->uncomp_size > INT64_MAX) {
			return OTEZIP_ERR_INCONS;
		}
		e->name = (char *)malloc (filename_len + 1u);
		if (!e->name || otezip_read_at (za->input, pos + sizeof (h), e->name, filename_len) != 0) {
			return OTEZIP_ERR_READ;
		}
		if (memchr (e->name, 0, filename_len)) {
			return OTEZIP_ERR_INCONS;
		}
		e->name[filename_len] = '\0';
		pos += entry_size;
	}
	if (pos != end) {
		return OTEZIP_ERR_INCONS;
	}
	for (size_t i = 0; i < n_entries; i++) {
		struct otezip_entry *e = &za->entries[i];
		ret = otezip_local_range (za->input, cd_ofs, e->flags, (uint16_t)strlen (e->name), e);
		if (ret != 0) {
			return ret;
		}
	}
	za->input->entry_capacity = n_entries;
	za->input->entry_metadata = metadata;
	return otezip_check_overlap (za);
}

/* --------------  codec table  --------------- */

/* One descriptor per ZIP method other than STORE: the single list behind
 * name lookup, read and write eligibility and the CLI help. Each exposes
 * zlib-style init/run/end calls; read-only methods have no encoder.
 * Wrappers adapt the few init functions that take extra arguments. */
typedef struct {
	uint16_t method;
	const char *name; /* for -z and otezip_method_from_string */
	const char *description;
	int legacy; /* private format of older releases: needs otezip_set_legacy_codecs */
	int (*dec_init)(z_stream *strm);
	int (*dec)(z_stream *strm, int flush);
	int (*dec_end)(z_stream *strm);
	int (*enc_init)(z_stream *strm);
	int (*enc)(z_stream *strm, int flush);
	int (*enc_end)(z_stream *strm);
	size_t (*enc_bound)(size_t in_size); /* output buffer size for in_size bytes */
	int streams; /* decoder can stop when output is full and resume later */
} otezip_codec;

#if OTEZIP_ENABLE_DEFLATE
static int otezip_inflate_init(z_stream *strm) {
	return otezip_inflateInit2 (strm, -MAX_WBITS); /* raw deflate, as stored in ZIP */
}
static int otezip_deflate_init(z_stream *strm) {
	return otezip_deflateInit2 (strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
}
static size_t otezip_deflate_bound(size_t n) {
	return compressBound ((unsigned long)n);
}
#endif
#if OTEZIP_ENABLE_ZSTD
static int otezip_zstd_init(z_stream *strm) {
	return zstdInit (strm, Z_DEFAULT_COMPRESSION);
}
static size_t otezip_zstd_bound(size_t n) {
	return n + 1024; /* frame header plus block headers */
}
#endif
#if OTEZIP_ENABLE_LZFSE
static int otezip_lzfse_init(z_stream *strm) {
	return lzfseInit (strm, Z_DEFAULT_COMPRESSION);
}
static size_t otezip_lzfse_bound(size_t n) {
	return n + n / 10 + 100;
}
#endif
#if OTEZIP_ENABLE_LZMA
static int otezip_lzma_init(z_stream *strm) {
	return lzmaInit (strm, Z_DEFAULT_COMPRESSION);
}
static size_t otezip_lzma_bound(size_t n) {
	return n + OTEZIP_LZMA_HEADER_SIZE + n / OTEZIP_LZMA_OVERHEAD_RATIO;
}
#endif
static const otezip_codec otezip_codecs[] = {
#if OTEZIP_ENABLE_DEFLATE
	{ OTEZIP_METHOD_DEFLATE, "deflate", "DEFLATE compression", 0,
		otezip_inflate_init, otezip_inflate, otezip_inflateEnd, otezip_deflate_init, otezip_deflate, otezip_deflateEnd, otezip_deflate_bound, 1 },
#endif
#if OTEZIP_ENABLE_BROTLI
	{ OTEZIP_METHOD_BROTLI, "brotli", "RFC 7932 Brotli (OTEZIP-specific ZIP method)", 0,
		otezip_brotli_decode_init, otezip_brotli_decode, otezip_brotli_decode_end,
		otezip_brotli_encode_noop, otezip_brotli_encode, otezip_brotli_encode_noop, otezip_brotli_bound, 1 },
	{ OTEZIP_METHOD_LEGACY_BROTLI, NULL, "legacy OTEZIP Brotli (read-only)", 1,
		otezip_legacy_brotli_init, otezip_legacy_brotli_decode, otezip_legacy_brotli_end,
		NULL, NULL, NULL, NULL, 1 },
#endif
#if OTEZIP_ENABLE_LZFSE
	{ OTEZIP_METHOD_APPLE_LZFSE, NULL, "Apple LZFSE (read-only)", 0,
		otezip_lzfse_decode_init, otezip_lzfse_decode, otezip_lzfse_decode_end,
		NULL, NULL, NULL, NULL, 1 },
	{ OTEZIP_METHOD_LZFSE, "lzfse", "legacy OTEZIP LZFSE", 1,
		lzfseDecompressInit, lzfseDecompress, lzfseDecompressEnd, otezip_lzfse_init, lzfseCompress, lzfseEnd, otezip_lzfse_bound, 0 },
#endif
#if OTEZIP_ENABLE_ZSTD
	{ OTEZIP_METHOD_ZSTD, "zstd", "legacy OTEZIP Zstandard", 1,
		zstdDecompressInit, zstdDecompress, zstdDecompressEnd, otezip_zstd_init, zstdCompress, zstdEnd, otezip_zstd_bound, 0 },
#endif
#if OTEZIP_ENABLE_LZMA
	{ OTEZIP_METHOD_LZMA, "lzma", "legacy OTEZIP LZMA", 1,
		lzmaDecompressInit, lzmaDecompress, lzmaDecompressEnd, otezip_lzma_init, lzmaCompress, lzmaEnd, otezip_lzma_bound, 1 },
#endif
	{ 0, NULL, NULL, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0 } /* sentinel */
};

static const otezip_codec *otezip_codec_find(uint16_t method) {
	for (const otezip_codec *c = otezip_codecs; c->dec; c++) {
		if (c->method == method) {
			return c;
		}
	}
	return NULL;
}

int otezip_method_is_supported(int method, int legacy) {
	if (method == OTEZIP_METHOD_STORE) {
		return 1;
	}
	if (method < 0 || method > UINT16_MAX) {
		return 0;
	}
	const otezip_codec *codec = otezip_codec_find ((uint16_t)method);
	return codec && codec->enc && (legacy || !codec->legacy);
}

int otezip_method_info_at(size_t index, otezip_method_info *info) {
	if (!info) {
		return -1;
	}
	if (index == 0) {
		info->name = "store";
		info->description = "Store files without compression";
		info->method = OTEZIP_METHOD_STORE;
		info->legacy = 0;
		return 0;
	}
	/* Only writable methods have names */
	for (const otezip_codec *c = otezip_codecs; c->dec; c++) {
		if (c->name && --index == 0) {
			info->name = c->name;
			info->description = c->description;
			info->method = c->method;
			info->legacy = c->legacy;
			return 0;
		}
	}
	return -1;
}

int otezip_method_from_string(const char *method_name) {
	otezip_method_info info;
	for (size_t i = 0; method_name && otezip_method_info_at (i, &info) == 0; i++) {
		if (strcmp (method_name, info.name) == 0) {
			return info.method;
		}
	}
	return -1;
}

/* Decompress exactly out_size bytes; returns 0 on success */
static int otezip_decompress(const otezip_codec *c, const uint8_t *in, uint32_t in_size, uint8_t *out, uint32_t out_size) {
	z_stream strm = { 0 };
	strm.next_in = in;
	strm.avail_in = in_size;
	strm.next_out = out;
	strm.avail_out = out_size;
	if (c->dec_init (&strm) != Z_OK) {
		return -1;
	}
	int ret = c->dec (&strm, Z_FINISH);
	c->dec_end (&strm);
	return (ret == Z_STREAM_END && strm.total_out == out_size && strm.avail_in == 0)? 0: -1;
}

/* Compress with codec c. Returns the compressed size and sets *out, or 0 if
 * the encoder failed or did not make the data smaller (caller stores it). */
static uint32_t otezip_compress_with(const otezip_codec *c, const uint8_t *in, size_t in_size, uint8_t **out) {
	size_t cap = c->enc_bound (in_size);
	if (cap > UINT_MAX || cap < in_size) {
		return 0;
	}
	uint8_t *buf = (uint8_t *)malloc (cap);
	if (!buf) {
		return 0;
	}
	z_stream strm = { 0 };
	if (c->enc_init (&strm) != Z_OK) {
		free (buf);
		return 0;
	}
	strm.next_in = in;
	strm.avail_in = (uInt)in_size;
	strm.next_out = buf;
	strm.avail_out = (uInt)cap;
	int ret;
	for (;;) {
		uLong in_before = strm.total_in;
		uLong out_before = strm.total_out;
		ret = c->enc (&strm, Z_FINISH);
		/* Every bound is >= in_size, so a full buffer means no gain either */
		if (ret != Z_OK || strm.total_out >= in_size ||
			(strm.total_in == in_before && strm.total_out == out_before)) {
			break;
		}
	}
	uint32_t size = (ret == Z_STREAM_END && strm.total_out < in_size)? (uint32_t)strm.total_out: 0;
	c->enc_end (&strm);
	if (!size) {
		free (buf);
		return 0;
	}
	*out = buf;
	return size;
}

static int otezip_entry_within_limits(const otezip_input *input, const struct otezip_entry *e) {
	const otezip_limits *limits = &input->limits;
	uint64_t size = e->uncomp_size;
	if (size > limits->max_total_output - input->output_used) {
		return 0;
	}
	if (size <= limits->max_expansion_slack) {
		return 1;
	}
	uint64_t excess = size - limits->max_expansion_slack;
	return e->comp_size && (excess - 1) / e->comp_size < limits->max_expansion_ratio;
}

/* Validate entry e and read its compressed data into *out (caller frees) */
static int otezip_read_compressed(zip_t *za, const struct otezip_entry *e, uint8_t **out) {
	/* read compressed data */
	uint8_t *cbuf = (uint8_t *)calloc (e->comp_size ? e->comp_size : 1, 1);
	if (!cbuf) {
		return -1;
	}
	if (e->comp_size && otezip_read_at (za->input, e->data_ofs, cbuf, e->comp_size) != 0) {
		free (cbuf);
		return -1;
	}
	*out = cbuf;
	return 0;
}

/* Compare a computed CRC with the entry's: fatal with otezip_verify_crc,
 * otherwise a warning. Returns 0 if the data is accepted. */
static int otezip_check_crc(int verify, uint32_t expected_crc, uint32_t computed_crc) {
	if (computed_crc == expected_crc) {
		return 0;
	}
	if (verify) {
		return -1;
	}
	fprintf (stderr, "Warning: CRC mismatch (expected 0x%08x, got 0x%08x)\n", expected_crc, computed_crc);
	return 0;
}

/* load entire (uncompressed) file into memory and hand ownership to caller;
 * used for methods whose decoders cannot stream their output */
static int otezip_extract_entry(zip_t *za, const struct otezip_entry *e,
		const otezip_codec *codec, uint8_t **out_buf, uint64_t *out_sz) {
	uint8_t *cbuf;
	if (otezip_read_compressed (za, e, &cbuf) != 0) {
		return -1;
	}
	uint8_t *ubuf = (uint8_t *)malloc (e->uncomp_size? e->uncomp_size: 1u);
	if (!ubuf || otezip_decompress (codec, cbuf, e->comp_size, ubuf, e->uncomp_size) != 0) {
		free (ubuf);
		free (cbuf);
		return -1;
	}
	free (cbuf);
	if (otezip_check_crc (za->input->verify_crc, e->crc32, otezip_crc32 (0, ubuf, e->uncomp_size)) != 0) {
		free (ubuf);
		return -1;
	}

	*out_buf = ubuf;
	*out_sz = e->uncomp_size;
	return 0;
}

/* Helper function to validate archive state */
static int otezip_is_valid(const zip_t *za) {
	return za && za->input;
}

/* --------------  public API implementation  --------------- */

int otezip_set_legacy_codecs(zip_t *za, int enabled) {
	if (!otezip_is_valid (za)) {
		return -1;
	}
	za->input->legacy_codecs = enabled != 0;
	return 0;
}

int otezip_set_default_method(zip_t *za, int method) {
	if (!otezip_is_valid (za) || za->mode != 1 || !otezip_method_is_supported (method, za->input->legacy_codecs)) {
		return -1;
	}
	za->default_method = (uint16_t)method;
	return 0;
}

int otezip_set_verify_crc(zip_t *za, int verify) {
	if (!otezip_is_valid (za)) {
		return -1;
	}
	za->input->verify_crc = verify != 0;
	return 0;
}

int otezip_set_limits(zip_t *za, const otezip_limits *limits) {
	if (!otezip_is_valid (za) || !limits || za->input->opened_entry) {
		return -1;
	}
	za->input->limits = *limits;
	return 0;
}

static int otezip_archive_free(zip_t *za);

zip_t *zip_open(const char *path, int flags, int *errorp) {
	zip_t *za = (zip_t *)calloc (1, sizeof (zip_t));
	const char *mode;
	int exists = 0;

	if (!za) {
		if (errorp) {
			*errorp = -1;
		}
		return NULL;
	}

	/* Initialize structure */
	za->default_method = 0; /* Default to store */

	if (flags & ZIP_CREATE) {
		if ((flags & ZIP_EXCL) && (flags & ZIP_TRUNCATE)) {
			if (errorp) {
				 *errorp = -1; /* incompatible flags */
			}
			free (za);
			return NULL;
		}

		/* Check if file exists */
		FILE *test = fopen (path, "rb");
		exists = (test != NULL);
		if (test) {
			fclose (test);
		}
		if (exists && (flags & ZIP_EXCL)) {
			if (errorp) {
				 *errorp = -1; /* file exists but EXCL set */
			}
			free (za);
			return NULL;
		}
		/* Existing archives are staged and published on close, also when
		 * truncated; new ones are created exclusively under their name. */
		mode = exists? "r+b": "w+b";
		za->mode = 1; /* write mode */
		za->next_index = 0;
	} else {
		/* Read-only mode */
		mode = "rb";
		za->mode = 0;
	}
	int truncate = za->mode == 1 && exists && (flags & ZIP_TRUNCATE);
#ifdef __wasi__
	/* No staged transactions here: truncate by replacing the file */
	if (truncate) {
		unlink (path);
		exists = truncate = 0;
		mode = "w+b";
	}
#endif
	int append = za->mode == 1 && exists;

	FILE *fp;
	if (append) {
		fp = otezip_open_append (path);
	} else if (mode[0] == 'w') {
		fp = otezip_open_new_zip (path);
	} else {
		fp = fopen (path, mode);
	}
	if (!fp) {
		if (errorp) {
			*errorp = ZIP_ER_OPEN;
		}
		free (za);
		return NULL;
	}
	otezip_input *input = (otezip_input *)calloc (1, sizeof (*input));
	if (!input) {
		if (errorp) {
			*errorp = ZIP_ER_READ;
		}
		fclose (fp);
		free (za);
		return NULL;
	}
	input->fp = fp;
	otezip_input_init (input);
	za->input = input;
	za->fp = fp;
	if ((append && otezip_append_snapshot (input, path, truncate) != 0) ||
		(za->mode == 1 && !append && otezip_track_created (input, path) != 0)) {
		if (errorp) {
			*errorp = ZIP_ER_OPEN;
		}
		otezip_archive_free (za);
		return NULL;
	}
	if (truncate) {
		/* Stage an empty archive; the original stays until close */
		if (otezip_stage_append (za, 0) != 0) {
			if (errorp) {
				*errorp = ZIP_ER_OPEN;
			}
			otezip_archive_free (za);
			return NULL;
		}
		za->write_offset = 0;
	} else if (!append) {
		int64_t size = otezip_seek (fp, 0, SEEK_END) == 0? otezip_tell (fp): -1;
		if (size < 0) {
			if (errorp) {
				*errorp = ZIP_ER_READ;
			}
			otezip_archive_free (za);
			return NULL;
		}
		input->size = (uint64_t)size;
	}
	if (za->mode == 0 || (append && !truncate)) {
		/* Load central directory for existing archive */
		uint64_t cd_ofs = 0;
		int load_result = otezip_load_central (za, &cd_ofs);
		if (load_result != 0) {
			/* Convert internal error codes to libzip error codes */
			if (errorp) {
				if (load_result == OTEZIP_ERR_READ) {
					*errorp = ZIP_ER_READ;
				} else if (load_result == OTEZIP_ERR_INCONS) {
					*errorp = ZIP_ER_INCONS;
				} else {
					 *errorp = ZIP_ER_NOZIP; /* Unknown error - not a zip */
				}
			}
			/* Never finalize a half-loaded archive: entries may lack names and
			 * writing a central directory would corrupt the existing file */
			otezip_archive_free (za);
			return NULL;
		}

		if (append) {
			if (otezip_stage_append (za, cd_ofs) != 0) {
				if (errorp) {
					*errorp = ZIP_ER_OPEN;
				}
				otezip_archive_free (za);
				return NULL;
			}
			za->next_index = za->n_entries;
			za->write_offset = cd_ofs;
		}
	}
	if (errorp) {
		*errorp = 0;
	}
	return za;
}

static int otezip_compress_data(const uint8_t *in_buf, size_t in_size, uint8_t **out_buf, uint64_t *out_size, uint16_t *method) {
	*out_buf = NULL;
	*out_size = 0;
	if (in_size > 0 && *method != OTEZIP_METHOD_STORE) {
		const otezip_codec *codec = otezip_codec_find (*method);
		if (!codec) {
			return -1;
		}
		uint32_t size = otezip_compress_with (codec, in_buf, in_size, out_buf);
		if (size) {
			*out_size = size;
			return 0;
		}
	}
	*out_buf = (uint8_t *)malloc (in_size? in_size: 1);
	if (!*out_buf) {
		return -1;
	}
	if (in_size) {
		memcpy (*out_buf, in_buf, in_size);
	}
	*out_size = (uint32_t)in_size;
	*method = OTEZIP_METHOD_STORE;
	return 0;
}

/* Add file to ZIP archive */
static int otezip_write_entry(zip_t *za, struct otezip_entry *e, const uint8_t *data) {
	uint64_t end = za->write_offset + 30u + strlen (e->name) + e->comp_size;
	if (za->write_failed || end > INT64_MAX) {
		return -1;
	}
	if (otezip_seek (za->fp, (int64_t)za->write_offset, SEEK_SET) != 0) {
		za->write_failed = 1;
		return -1;
	}
	if (!otezip_write_header (za->fp, e, 0) ||
		fwrite (data, 1, e->comp_size, za->fp) != e->comp_size || fflush (za->fp) != 0) {
		za->write_failed = 1;
		return -1;
	}
	e->local_hdr_ofs = za->write_offset;
	e->data_ofs = end - e->comp_size;
	e->end_ofs = end;
	e->flags = 0;
	za->write_offset = end;
	if (end > za->input->size) {
		za->input->size = end;
	}
	return 0;
}

/* Stream a single pass. Return 1 to retry incompressible input as STORE. */
static int otezip_encode_chunks(FILE *fp, struct otezip_entry *e, const zip_source_t *src,
		uint8_t *input, uint8_t *output) {
	const otezip_codec *codec = otezip_codec_find (e->method);
	z_stream strm = {0};
	if ((src->file && otezip_seek (src->file, 0, SEEK_SET)) ||
		(codec && codec->enc_init (&strm) != Z_OK)) {
		return -1;
	}
	e->crc32 = 0;
	e->comp_size = 0;
	int result = -1;
	uint64_t pos = 0;
	while (pos < src->len) {
		size_t n = src->len - pos > OTEZIP_INPUT_CHUNK? OTEZIP_INPUT_CHUNK: (size_t)(src->len - pos);
		const uint8_t *data = input;
		if (src->file) {
			if (fread (input, 1, n, src->file) != n) {
				goto done;
			}
		} else {
			data = (const uint8_t *)src->buf + (size_t)pos;
		}
		e->crc32 = otezip_crc32 (e->crc32, data, n);
		pos += n;
		if (codec) {
			/* Fixed Huffman symbols need less than two bytes per input byte. */
			strm.next_in = data;
			strm.avail_in = (uInt)n;
			strm.next_out = output;
			strm.avail_out = 2 * OTEZIP_INPUT_CHUNK;
			int last = pos == src->len;
			int ret = codec->enc (&strm, last? Z_FINISH: Z_NO_FLUSH);
			if (ret != (last? Z_STREAM_END: Z_OK) || strm.avail_in) {
				goto done;
			}
			n = 2 * OTEZIP_INPUT_CHUNK - strm.avail_out;
			data = output;
			if (e->comp_size + n >= src->len) {
				result = 1;
				goto done;
			}
		}
		if (fwrite (data, 1, n, fp) != n) {
			goto done;
		}
		e->comp_size += n;
	}
	result = 0;
done:
	if (codec) {
		codec->enc_end (&strm);
	}
	return result;
}

static int otezip_write_stream(zip_t *za, struct otezip_entry *e, const zip_source_t *src) {
	uint64_t header = 30u + strlen (e->name) + (src->len >= UINT32_MAX? 20u: 0u);
	if (za->write_failed || za->write_offset > INT64_MAX - header ||
		src->len > INT64_MAX - header - za->write_offset) {
		return -1;
	}
	uint8_t *buf = (uint8_t *)malloc (OTEZIP_INPUT_CHUNK * (e->method? 3: 1));
	if (!buf) {
		return -1;
	}
	e->local_hdr_ofs = za->write_offset;
	e->data_ofs = za->write_offset + header;
	e->flags = 0;
	int ret;
	do {
		if (otezip_seek (za->fp, (int64_t)e->data_ofs, SEEK_SET)) {
			ret = -1;
			break;
		}
		ret = otezip_encode_chunks (za->fp, e, src, buf, buf + OTEZIP_INPUT_CHUNK);
		if (ret == 1) {
			e->method = OTEZIP_METHOD_STORE;
		}
	} while (ret == 1);
	free (buf);
	/* Fill the reserved header once sizes and CRC are known. */
	if (ret || otezip_seek (za->fp, (int64_t)e->local_hdr_ofs, SEEK_SET) ||
		otezip_write_header (za->fp, e, 0) != header || fflush (za->fp)) {
		za->write_failed = 1;
		return -1;
	}
	e->end_ofs = e->data_ofs + e->comp_size;
	za->input->size = za->write_offset = e->end_ofs;
	return 0;
}

static int otezip_write_source(zip_t *za, struct otezip_entry *e, const zip_source_t *src) {
	if (!src->file && (src->len > SIZE_MAX || (!src->buf && src->len))) {
		return -1;
	}
	e->uncomp_size = src->len;
	if (src->len > OTEZIP_INPUT_CHUNK &&
		(e->method == OTEZIP_METHOD_STORE || e->method == OTEZIP_METHOD_DEFLATE)) {
		return otezip_write_stream (za, e, src);
	}
	/* Whole-buffer codecs retain their existing size limit. */
	if (src->len > OTEZIP_MAX_PAYLOAD) {
		return -1;
	}
	size_t size = (size_t)src->len;
	const uint8_t *data = (const uint8_t *)src->buf;
	uint8_t *buf = NULL;
	if (src->file && size) {
		buf = (uint8_t *)malloc (size);
		if (!buf || otezip_seek (src->file, 0, SEEK_SET) || fread (buf, 1, size, src->file) != size) {
			free (buf);
			return -1;
		}
		data = buf;
	}
	e->crc32 = otezip_crc32 (0, data, size);
	uint8_t *out = NULL;
	int ret = otezip_compress_data (data, size, &out, &e->comp_size, &e->method);
	free (buf);
	if (!ret) {
		ret = otezip_write_entry (za, e, out);
		free (out);
	}
	return ret;
}

zip_int64_t zip_file_add(zip_t *za, const char *name, zip_source_t *src, zip_flags_t flags) {
	(void)flags;
	if (!otezip_is_valid (za) || !name || !*name || !src ||
		za->mode != 1 ||
		!otezip_method_is_supported (za->default_method, za->input->legacy_codecs)) {
		return -1;
	}
	size_t nlen = strlen (name) + 1;
	uint64_t charge = sizeof (*za->entries) + nlen;
	otezip_input *input = za->input;
	if (nlen - 1 > OTEZIP_MAX_FIELD_LEN || charge > OTEZIP_MAX_METADATA - input->entry_metadata) {
		return -1;
	}
	if (za->n_entries == input->entry_capacity) {
		size_t capacity = input->entry_capacity? input->entry_capacity * 2: 16;
		size_t limit = OTEZIP_MAX_METADATA / sizeof (*za->entries);
		if (capacity > limit) {
			capacity = limit;
		}
		struct otezip_entry *entries = realloc (za->entries, capacity * sizeof (*entries));
		if (!entries) {
			return -1;
		}
		za->entries = entries;
		input->entry_capacity = capacity;
	}

	struct otezip_entry *e = &za->entries[za->n_entries];
	memset (e, 0, sizeof (*e));
	e->name = (char *)malloc (nlen);
	if (!e->name) {
		return -1;
	}
	memcpy (e->name, name, nlen);

	e->method = za->default_method;
	otezip_get_dostime (&e->file_time, &e->file_date);
	e->external_attr = (uint32_t)0100644 << 16;
	if (otezip_write_source (za, e, src)) {
		free (e->name);
		return -1;
	}
	zip_source_free (src);

	/* Increment entry count */
	zip_uint64_t index = za->n_entries;
	za->n_entries++;
	input->entry_metadata += charge;
	za->next_index = za->n_entries;

	return (zip_int64_t)index;
}

int zip_set_file_compression(zip_t *za, zip_uint64_t index, zip_int32_t comp, zip_uint32_t comp_flags) {
	(void)comp_flags;
	if (!otezip_is_valid (za) || index >= za->n_entries || za->mode != 1 ||
		!otezip_method_is_supported (comp, za->input->legacy_codecs)) {
		return -1;
	}
	struct otezip_entry updated = za->entries[index];
	if (updated.method == comp) {
		return 0;
	}
	zip_file_t *zf = zip_fopen_index (za, index, 0);
	if (!zf) {
		return -1;
	}
	updated.method = (uint16_t)comp;
	int ret = -1;
	if (updated.uncomp_size > OTEZIP_INPUT_CHUNK &&
		(comp == OTEZIP_METHOD_STORE || comp == OTEZIP_METHOD_DEFLATE)) {
		/* A seekable copy allows a STORE retry without decoding twice or
		 * mixing reads and writes on the same archive stream. */
		FILE *tmp = tmpfile ();
		if (tmp) {
			uint8_t chunk[OTEZIP_INPUT_CHUNK];
			zip_int64_t got;
			while ((got = zip_fread (zf, chunk, sizeof (chunk))) > 0) {
				if (fwrite (chunk, 1, (size_t)got, tmp) != (size_t)got) {
					break;
				}
			}
			if (got == 0 && !fflush (tmp)) {
				zip_source_t src = { NULL, updated.uncomp_size, 0, tmp };
				ret = otezip_write_source (za, &updated, &src);
			}
			fclose (tmp);
		}
	} else if (updated.uncomp_size <= OTEZIP_MAX_PAYLOAD &&
		updated.uncomp_size < za->input->limits.max_buffered_bytes - za->input->buffer_used) {
		size_t size = (size_t)updated.uncomp_size;
		uint8_t *data = (uint8_t *)malloc (size? size: 1u);
		size_t read = 0;
		while (data && read < size) {
			zip_int64_t got = zip_fread (zf, data + read, size - read);
			if (got <= 0) {
				break;
			}
			read += (size_t)got;
		}
		if (data && read == size) {
			zip_source_t src = { data, size, 0, NULL };
			ret = otezip_write_source (za, &updated, &src);
		}
		free (data);
	}
	zip_fclose (zf);
	if (!ret) {
		za->entries[index] = updated;
	}
	return ret;
}

/* Finalize ZIP file before closing - write central directory */
static int otezip_finalize_archive(zip_t *za) {
	if (!otezip_is_valid (za) || !za->fp || za->mode != 1) {
		return -1;
	}
	if (za->write_failed || za->write_offset > INT64_MAX ||
		otezip_seek (za->fp, (int64_t)za->write_offset, SEEK_SET) != 0) {
		return -1;
	}
	uint64_t cd_size_acc = 0;
	for (zip_uint64_t i = 0; i < za->n_entries; i++) {
		struct otezip_entry *e = &za->entries[i];
		uint32_t written = otezip_write_header (za->fp, e, 1);
		if (!written) {
			return -1;
		}
		cd_size_acc += written;
		if (cd_size_acc > OTEZIP_MAX_DIRECTORY) {
			return -1;
		}
	}

	if (otezip_write_end_of_central_directory (za->fp, za->n_entries,
		(uint32_t)cd_size_acc, za->write_offset) != 0) {
		return -1;
	}
	/* Drop leftovers of a longer previous archive (e.g. an old comment) */
	return otezip_truncate_here (za->fp);
}

/* Releases the handle without writing anything. Staged changes and new
 * archives that were never completed are removed. */
static int otezip_archive_free(zip_t *za) {
	int ret = 0;
	if (za->input) {
		/* Readers can outlive the archive. Release the append lock now,
		 * while their reference keeps the staged input available. */
		otezip_append *append = za->input->append;
		if (append && za->input->refs > 1) {
			otezip_append_unlock (append);
		}
		ret = otezip_input_close (za->input);
	}
	for (zip_uint64_t i = 0; i < za->n_entries; i++) {
		free (za->entries[i].name);
	}
	free (za->entries);
	free (za);
	return ret;
}

int zip_close(zip_t *za) {
	if (!otezip_is_valid (za)) {
		free (za);
		return -1;
	}
	if (za->mode == 1) {
		otezip_append *append = za->input->append;
		int created = append && append->created;
		int changed = !append || created || append->replace ||
			za->write_offset != append->original_offset;
		if (changed || za->write_failed) {
			/* On failure the handle stays open, as in libzip: retry, or
			 * zip_discard to drop the changes. */
			if (otezip_finalize_archive (za) != 0 ||
				(created && otezip_close_created (za) != 0) ||
				(append && !created && otezip_publish_append (za) != 0)) {
				return -1;
			}
		}
		if (created) {
			/* Complete: keep the new archive */
			free (append->stage);
			append->stage = NULL;
		}
	}
	return otezip_archive_free (za);
}

void zip_discard(zip_t *za) {
	if (za) {
		otezip_archive_free (za);
	}
}

zip_uint64_t zip_get_num_files(zip_t *za) {
	return za? za->n_entries: 0u;
}

zip_int64_t zip_name_locate(zip_t *za, const char *fname, zip_flags_t flags) {
	(void)flags; /* flags (case sensitivity etc.) not implemented */
	if (!otezip_is_valid (za) || !fname) {
		return -1;
	}

	for (zip_uint64_t i = 0; i < za->n_entries; i++) {
		if (strcmp (za->entries[i].name, fname) == 0) {
			return (zip_int64_t)i;
		}
	}
	return -1;
}

/* Each stream owns its input reference and its own read position. */
#define OTEZIP_INPUT_REFILL 1024u
typedef struct {
	const otezip_codec *codec; /* NULL for STORE */
	otezip_input *input;
	uint8_t *cbuf;
	z_stream strm;
	uint64_t next_offset;
	uint64_t input_left;
	uint32_t capacity;
	uint32_t crc;
	uint32_t expected_crc;
	int verify_crc;
	int ended; /* decoder reported the end of the stream */
	int failed;
} otezip_stream;

static void otezip_stream_free(otezip_stream *st) {
	if (st->codec) {
		st->codec->dec_end (&st->strm);
	}
	free (st->cbuf);
	otezip_input_close (st->input);
	free (st);
}

static int otezip_stream_decode(otezip_stream *st) {
	z_stream *strm = &st->strm;
	for (;;) {
		if (st->input_left && strm->avail_in < OTEZIP_INPUT_REFILL) {
			uint32_t space = st->capacity - strm->avail_in;
			uint32_t n = st->input_left < space? st->input_left: space;
			if (strm->avail_in && strm->next_in != st->cbuf) {
				memmove (st->cbuf, strm->next_in, strm->avail_in);
			}
			if (otezip_read_payload (st->input, st->next_offset, st->cbuf + strm->avail_in, n) != 0) {
				return Z_ERRNO;
			}
			strm->next_in = st->cbuf;
			strm->avail_in += n;
			st->next_offset += n;
			st->input_left -= n;
		}

		uLong before = strm->total_in;
		uLong written = strm->total_out;
		int ret = st->codec->dec (strm, st->input_left? Z_NO_FLUSH: Z_FINISH);
		if (ret == Z_STREAM_END) {
			return st->input_left || strm->avail_in? Z_DATA_ERROR: Z_STREAM_END;
		}
		if ((ret != Z_OK && ret != Z_BUF_ERROR) || !strm->avail_out || !st->input_left) {
			return ret;
		}
		if (strm->avail_in >= OTEZIP_INPUT_REFILL ||
			(strm->total_in == before && strm->total_out == written && strm->avail_in == st->capacity)) {
			return Z_DATA_ERROR;
		}
	}
}

/* Once all declared bytes were produced, require the stream to end exactly
 * there and the CRC to match. Returns 0 if the entry is valid. */
static int otezip_stream_finish(otezip_stream *st) {
	if (st->codec && !st->ended) {
		uint8_t extra;
		st->strm.next_out = &extra;
		st->strm.avail_out = 1;
		int ret = otezip_stream_decode (st);
		if (ret != Z_STREAM_END || st->strm.avail_out != 1) {
			return -1; /* more data than declared, or a corrupt stream */
		}
	}
	if (st->codec && st->strm.avail_in != 0) {
		return -1;
	}
	return otezip_check_crc (st->verify_crc, st->expected_crc, st->crc);
}

zip_file_t *zip_fopen_index(zip_t *za, zip_uint64_t index, zip_flags_t flags) {
	(void)flags;
	if (!otezip_is_valid (za) || index >= za->n_entries) {
		return NULL;
	}
	struct otezip_entry *e = &za->entries[index];
	otezip_input *input = za->input;
	const otezip_codec *codec = otezip_codec_find (e->method);
	int stored = e->method == OTEZIP_METHOD_STORE;
	if ((!stored && (!codec || (codec->legacy && !input->legacy_codecs))) ||
		!otezip_entry_within_limits (input, e)) {
		return NULL;
	}
	if (e->method == OTEZIP_METHOD_LZMA) {
		static const uint8_t legacy_properties[] = { 0x5d, 0, 0, 0, 1 };
		uint8_t properties[sizeof (legacy_properties)];
		if (e->comp_size < sizeof (properties) ||
			otezip_read_payload (input, e->data_ofs, properties, sizeof (properties)) != 0 ||
			memcmp (properties, legacy_properties, sizeof (properties)) != 0) {
			return NULL;
		}
	}
	int streams = stored || codec->streams;
	if (!stored && e->method != OTEZIP_METHOD_DEFLATE &&
		(e->comp_size > OTEZIP_MAX_PAYLOAD || e->uncomp_size > OTEZIP_MAX_PAYLOAD)) {
		return NULL;
	}
	uint64_t capacity = e->comp_size < OTEZIP_INPUT_CHUNK? e->comp_size: OTEZIP_INPUT_CHUNK;
	uint64_t charge = sizeof (zip_file_t);
	charge += streams? sizeof (otezip_stream): (uint64_t)e->comp_size + e->uncomp_size + 2 + 512 * 1024u;
	if (streams && codec) {
		/* Input chunk, window and decoder tables. */
		uint64_t workspace = e->method == OTEZIP_METHOD_BROTLI? 0: 65536;
#if OTEZIP_ENABLE_LZFSE
		if (e->method == OTEZIP_METHOD_APPLE_LZFSE) {
			workspace = otezip_lzfse_buffer_charge (e->comp_size);
		}
#endif
		charge += (capacity? capacity: 1) + workspace;
	}
	if (charge > input->limits.max_buffered_bytes - input->buffer_used) {
		return NULL;
	}
	zip_file_t *zf = (zip_file_t *)calloc (1, sizeof (zip_file_t));
	if (!zf) {
		return NULL;
	}
	zf->size = e->uncomp_size;
	if (!streams) {
		/* Decoder cannot stream: decompress the whole entry now */
		if (otezip_extract_entry (za, e, codec, &zf->data, &zf->size) != 0) {
			free (zf);
			return NULL;
		}
		zf->buffer_charge = (uint64_t)e->uncomp_size + 1u + sizeof (zip_file_t);
		zf->budget = input;
		input->refs++;
		input->buffer_used += zf->buffer_charge;
		input->output_used += zf->size;
		input->opened_entry = 1;
		return zf;
	}
	otezip_stream *st = (otezip_stream *)calloc (1, sizeof (*st));
	if (!st) {
		free (zf);
		return NULL;
	}
	st->input = za->input;
	st->input->refs++;
	st->expected_crc = e->crc32;
	st->verify_crc = input->verify_crc;
	st->next_offset = e->data_ofs;
	input->buffer_used += charge;
	if (codec) {
		st->input_left = e->comp_size;
		st->capacity = (uint32_t)capacity;
		st->cbuf = (uint8_t *)malloc (st->capacity? st->capacity: 1u);
		st->strm.next_in = st->cbuf;
		st->strm.opaque = input;
		if (!st->cbuf || codec->dec_init (&st->strm) != Z_OK) {
			input->buffer_used -= charge;
			otezip_stream_free (st);
			free (zf);
			return NULL;
		}
		st->codec = codec;
	}
	zf->stream = st;
	/* Empty entries are complete right away; validate them at open */
	if (zf->size == 0 && otezip_stream_finish (st) != 0) {
		input->buffer_used -= charge;
		otezip_stream_free (st);
		free (zf);
		return NULL;
	}
	zf->buffer_charge = charge;
	zf->budget = input;
	input->output_used += zf->size;
	input->opened_entry = 1;
	return zf;
}

int zip_fclose(zip_file_t *zf) {
	if (!zf) {
		return -1;
	}
	zf->budget->buffer_used -= zf->buffer_charge;
	if (zf->stream) {
		zf->budget->output_used -= zf->size - zf->pos;
		otezip_stream_free ((otezip_stream *)zf->stream);
	} else {
		otezip_input_close (zf->budget);
	}
	free (zf->data);
	free (zf);
	return 0;
}

/* Decode up to nbytes of a streamed entry into buf */
static zip_int64_t otezip_stream_read(zip_file_t *zf, uint8_t *buf, zip_uint64_t nbytes) {
	otezip_stream *st = (otezip_stream *)zf->stream;
	if (st->failed) {
		return -1;
	}
	zip_uint64_t remaining = zf->size - zf->pos;
	if (nbytes > remaining) {
		nbytes = remaining;
	}
	if (nbytes > UINT_MAX) {
		nbytes = UINT_MAX;
	}
	if (nbytes == 0) {
		return 0;
	}
	zip_uint64_t got = nbytes;
	if (!st->codec) {
		if (otezip_read_payload (st->input, st->next_offset + zf->pos, buf, (size_t)nbytes) != 0) {
			st->failed = 1;
			return -1;
		}
	} else {
		st->strm.next_out = buf;
		st->strm.avail_out = (uInt)nbytes;
		int ret = otezip_stream_decode (st);
		got = nbytes - st->strm.avail_out;
		if (ret == Z_STREAM_END) {
			st->ended = 1;
		}
		/* No progress, a decoder error, or the stream ended short */
		if ((ret != Z_OK && ret != Z_BUF_ERROR && ret != Z_STREAM_END) || got == 0 ||
			(st->ended && zf->pos + got < zf->size)) {
			zf->pos += got;
			st->failed = 1;
			return -1;
		}
	}
	st->crc = otezip_crc32 (st->crc, buf, (size_t)got);
	zf->pos += got;
	if (zf->pos == zf->size && otezip_stream_finish (st) != 0) {
		st->failed = 1;
		return -1;
	}
	return (zip_int64_t)got;
}

zip_int64_t zip_fread(zip_file_t *zf, void *buf, zip_uint64_t nbytes) {
	if (!zf || !buf) {
		return -1;
	}
	if (zf->stream) {
		return otezip_stream_read (zf, (uint8_t *)buf, nbytes);
	}
	if (zf->pos >= zf->size) {
		return 0;
	}
	zip_uint64_t remaining = zf->size - zf->pos;
	zip_uint64_t to_copy = (nbytes < remaining)? nbytes: remaining;
	memcpy (buf, (uint8_t *)zf->data + zf->pos, to_copy);
	zf->pos += to_copy;
	return (zip_int64_t)to_copy;
}

void zip_stat_init(zip_stat_t *st) {
	if (!st) {
		return;
	}
	st->valid = 0;
	st->name = NULL;
	st->index = ZIP_UINT64_MAX;
	st->size = 0;
	st->comp_size = 0;
	st->mtime = (time_t)-1;
	st->crc = 0;
	st->comp_method = ZIP_CM_STORE;
}

int zip_stat_index(zip_t *za, zip_uint64_t index, zip_flags_t flags, zip_stat_t *st) {
	(void)flags;
	if (!otezip_is_valid (za) || !st || index >= za->n_entries) {
		return -1;
	}
	zip_stat_init (st);
	struct otezip_entry *e = &za->entries[index];
	st->name = e->name;
	st->index = index;
	st->size = e->uncomp_size;
	st->comp_size = e->comp_size;
	st->crc = e->crc32;
	st->comp_method = e->method;
	st->valid = ZIP_STAT_NAME | ZIP_STAT_INDEX | ZIP_STAT_SIZE | ZIP_STAT_COMP_SIZE | ZIP_STAT_CRC | ZIP_STAT_COMP_METHOD;
	return 0;
}

const char *zip_get_name(zip_t *za, zip_uint64_t index, zip_flags_t flags) {
	(void)flags;
	if (!otezip_is_valid (za) || index >= za->n_entries) {
		return NULL;
	}
	return za->entries[index].name;
}

int zip_stat(zip_t *za, const char *fname, zip_flags_t flags, zip_stat_t *st) {
	zip_int64_t index = zip_name_locate (za, fname, flags);
	if (index < 0) {
		return -1;
	}
	return zip_stat_index (za, (zip_uint64_t)index, flags, st);
}

zip_t *zip_open_from_source(zip_source_t *src, int flags, zip_error_t *error) {
	int code = ZIP_ER_INVAL;
	zip_t *za = NULL;
	if (src && src->buf && src->len <= SIZE_MAX && src->len <= INT64_MAX &&
		!(flags & (ZIP_CREATE | ZIP_EXCL | ZIP_TRUNCATE))) {
		code = ZIP_ER_READ;
		za = (zip_t *)calloc (1, sizeof (*za));
		otezip_input *input = (otezip_input *)calloc (1, sizeof (*input));
		if (za && input) {
			input->source = src;
			input->size = src->len;
			otezip_input_init (input);
			za->input = input;
			uint64_t cd_offset;
			int ret = otezip_load_central (za, &cd_offset);
			if (ret == 0) {
				code = ZIP_ER_OK;
			} else {
				code = ret == OTEZIP_ERR_INCONS? ZIP_ER_INCONS: ZIP_ER_READ;
				input->source = NULL;
				otezip_archive_free (za);
				za = NULL;
			}
		} else {
			free (input);
			free (za);
			za = NULL;
		}
	}
	if (error) {
		error->zip_err = code;
		error->sys_err = 0;
	}
	return za;
}

/* Write a local or central header, including any required ZIP64 fields. */
static uint32_t otezip_write_header(FILE *fp, const struct otezip_entry *e, int central) {
	uint8_t header[46] = {0}, extra[28];
	uint16_t name_len = (uint16_t)strlen (e->name);
	uint16_t len = 0;
	int wide = e->uncomp_size >= UINT32_MAX || e->comp_size >= UINT32_MAX;
	int offset = central && e->local_hdr_ofs >= UINT32_MAX;
	if (wide || offset) {
		otezip_wr16 (extra, 1);
		len = 4;
		if (wide) {
			otezip_write_le64 (extra + len, e->uncomp_size);
			otezip_write_le64 (extra + len + 8, e->comp_size);
			len += 16;
		}
		if (offset) {
			otezip_write_le64 (extra + len, e->local_hdr_ofs);
			len += 8;
		}
		otezip_wr16 (extra + 2, len - 4);
	}

	size_t size = central? 46: 30;
	otezip_wr32 (header, central? OTEZIP_SIG_CDH: OTEZIP_SIG_LFH);
	if (central) {
		otezip_wr16 (header + 4, len? 0x032d: 0x031e);
		otezip_wr32 (header + 38, e->external_attr);
		otezip_wr32 (header + 42, offset? UINT32_MAX: (uint32_t)e->local_hdr_ofs);
	}
	/* The common fields follow the optional version-made-by word. */
	uint8_t *p = header + (central? 6: 4);
	otezip_wr16 (p, len? 45: 20);
	otezip_wr16 (p + 2, central? e->flags: 0);
	otezip_wr16 (p + 4, e->method);
	otezip_wr16 (p + 6, e->file_time);
	otezip_wr16 (p + 8, e->file_date);
	otezip_wr32 (p + 10, e->crc32);
	otezip_wr32 (p + 14, wide? UINT32_MAX: (uint32_t)e->comp_size);
	otezip_wr32 (p + 18, wide? UINT32_MAX: (uint32_t)e->uncomp_size);
	otezip_wr16 (p + 22, name_len);
	otezip_wr16 (p + 24, len);
	if (fwrite (header, 1, size, fp) != size ||
		fwrite (e->name, 1, name_len, fp) != name_len ||
		fwrite (extra, 1, len, fp) != len) {
		return 0;
	}
	return (uint32_t)size + name_len + len;
}

/* Helper function to write end of central directory record */
static int otezip_write_end_of_central_directory(FILE *fp, uint64_t num_entries, uint32_t central_dir_size, uint64_t central_dir_offset) {
	if (num_entries > UINT16_MAX || central_dir_offset >= UINT32_MAX) {
		uint8_t record[56] = {0}, locator[20] = {0};
		otezip_wr32 (record, OTEZIP_SIG_EOCD64);
		otezip_write_le64 (record + 4, sizeof (record) - 12);
		otezip_wr16 (record + 12, 45); /* ZIP 4.5 */
		otezip_wr16 (record + 14, 45);
		otezip_write_le64 (record + 24, num_entries);
		otezip_write_le64 (record + 32, num_entries);
		otezip_write_le64 (record + 40, central_dir_size);
		otezip_write_le64 (record + 48, central_dir_offset);

		otezip_wr32 (locator, OTEZIP_SIG_LOCATOR64);
		otezip_write_le64 (locator + 8, (uint64_t)central_dir_offset + central_dir_size);
		otezip_wr32 (locator + 16, 1);
		if (fwrite (record, 1, sizeof (record), fp) != sizeof (record) ||
			fwrite (locator, 1, sizeof (locator), fp) != sizeof (locator)) {
			return -1;
		}
		if (num_entries > UINT16_MAX) {
			num_entries = UINT16_MAX;
		}
		if (central_dir_offset >= UINT32_MAX) {
			central_dir_offset = UINT32_MAX;
		}
	}
	uint8_t eocd[22] = {0};
	otezip_wr32 (eocd, OTEZIP_SIG_EOCD);
	otezip_wr16 (eocd + 8, (uint16_t)num_entries);
	otezip_wr16 (eocd + 10, (uint16_t)num_entries);
	otezip_wr32 (eocd + 12, central_dir_size);
	otezip_wr32 (eocd + 16, (uint32_t)central_dir_offset);
	return fwrite (eocd, 1, sizeof (eocd), fp) == sizeof (eocd)? 0: -1;
}

zip_source_t *zip_source_buffer(zip_t *za, const void *data, zip_uint64_t len, int freep) {
	(void)za;
	zip_source_t *src = (zip_source_t *)malloc (sizeof (zip_source_t));
	if (!src) {
		return NULL; /* data stays owned by the caller */
	}
	src->buf = data;
	src->len = len;
	src->freep = freep;
	src->file = NULL;
	return src;
}

zip_source_t *otezip_source_file(FILE *file) {
	if (!file || otezip_seek (file, 0, SEEK_END) != 0) {
		return NULL;
	}
	int64_t len = otezip_tell (file);
	if (len < 0 || otezip_seek (file, 0, SEEK_SET) != 0) {
		return NULL;
	}
	zip_source_t *src = zip_source_buffer (NULL, NULL, (uint64_t)len, 0);
	if (src) {
		src->file = file;
	}
	return src;
}

zip_source_t *zip_source_buffer_create(const void *data, zip_uint64_t len, int freep, zip_error_t *error) {
	(void)error;
	return zip_source_buffer (NULL, data, len, freep);
}

void zip_source_free(zip_source_t *src) {
	if (!src) {
		return;
	}
	if (src->freep && src->buf) {
		free ((void *)src->buf);
	}
	free (src);
}

/* Helper to replace entry data at an existing index */
static int otezip_replace_entry_data(zip_t *za, zip_uint64_t index, zip_source_t *src) {
	if (!otezip_is_valid (za) || index >= za->n_entries || !src) {
		return -1;
	}
	if (za->mode != 1) {
		return -1;
	}
	struct otezip_entry updated = za->entries[index];
	if (!otezip_method_is_supported (updated.method, za->input->legacy_codecs)) {
		return -1;
	}
	int ret = otezip_write_source (za, &updated, src);
	if (ret == 0) {
		za->entries[index] = updated;
		zip_source_free (src);
	}
	return ret;
}

int zip_file_replace(zip_t *za, zip_uint64_t index, zip_source_t *src, zip_flags_t flags) {
	(void)flags;
	if (otezip_replace_entry_data (za, index, src) != 0) {
		return -1;
	}
	return 0;
}

/* Deprecated functions - just forward to the new API */
int zip_replace(zip_t *za, zip_uint64_t index, zip_source_t *src) {
	return zip_file_replace (za, index, src, 0);
}

zip_int64_t zip_add(zip_t *za, const char *name, zip_source_t *src) {
	return zip_file_add (za, name, src, 0);
}
