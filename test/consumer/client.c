/* A downstream consumer of the installed headers, built as C99 and as C++
 * (client.cpp) against both the Make and Meson libraries. Taking the address
 * of every public function and variable makes a missing definition or a
 * declaration outside extern "C" fail at link time; check_symbols.sh keeps
 * this list in step with the headers. */

#ifdef OTEZIP_BARE_INCLUDES
/* The compatibility include path serves the bare names */
#include <zip.h>
#include <zlib.h>
#ifndef OTEZIP_ZLIB_H
#error "<zlib.h> did not resolve to OTEZIP with the compatibility path"
#endif
#else
#include <otezip/zip.h>
#include <otezip/zlib.h>
#endif

#include <stdio.h>
#include <string.h>

typedef void (*any_fn)(void);

static const any_fn functions[] = {
	(any_fn)zip_open, (any_fn)zip_open_from_source, (any_fn)zip_close, (any_fn)zip_discard,
	(any_fn)zip_get_num_files, (any_fn)zip_name_locate, (any_fn)zip_get_name,
	(any_fn)zip_fopen_index, (any_fn)zip_fclose, (any_fn)zip_fread,
	(any_fn)otezip_source_file, (any_fn)zip_source_buffer, (any_fn)zip_source_buffer_create, (any_fn)zip_source_free,
	(any_fn)zip_file_add, (any_fn)zip_file_replace, (any_fn)zip_replace, (any_fn)zip_add,
	(any_fn)zip_set_file_compression, (any_fn)zip_stat, (any_fn)zip_stat_index, (any_fn)zip_stat_init,
	(any_fn)otezip_set_limits, (any_fn)otezip_set_verify_crc, (any_fn)otezip_set_legacy_codecs,
	(any_fn)otezip_method_is_supported, (any_fn)otezip_set_default_method,
	(any_fn)otezip_method_info_at, (any_fn)otezip_method_from_string,
	(any_fn)otezip_inflateInit2, (any_fn)otezip_inflateInit2_, (any_fn)otezip_inflate, (any_fn)otezip_inflateEnd,
	(any_fn)otezip_deflateInit2, (any_fn)otezip_deflateInit2_, (any_fn)otezip_deflate, (any_fn)otezip_deflateEnd,
};

static const void *const variables[] = {
	&otezip_verify_crc, &otezip_max_expansion_ratio, &otezip_max_expansion_slack, &otezip_ignore_zipbomb,
};

/* An empty archive: just the end of central directory record */
static const unsigned char empty_zip[22] = { 0x50, 0x4b, 0x05, 0x06 };

int main(void) {
	for (size_t i = 0; i < sizeof (functions) / sizeof (functions[0]); i++) {
		if (!functions[i]) {
			return 1;
		}
	}
	for (size_t i = 0; i < sizeof (variables) / sizeof (variables[0]); i++) {
		if (!variables[i]) {
			return 1;
		}
	}

	zip_error_t error;
	zip_source_t *src = zip_source_buffer_create (empty_zip, sizeof (empty_zip), 0, &error);
	zip_t *za = src? zip_open_from_source (src, ZIP_RDONLY, &error): NULL;
	if (!za || zip_get_num_files (za) != 0 || zip_close (za) != 0) {
		puts ("FAIL: reading an empty archive");
		return 1;
	}

	/* Raw DEFLATE round trip through the zlib-compatible names */
	static const char text[] = "consumer consumer consumer consumer";
	unsigned char packed[128], plain[sizeof (text)];
	z_stream c;
	memset (&c, 0, sizeof (c));
	c.next_in = (const Bytef *)text;
	c.avail_in = sizeof (text);
	c.next_out = packed;
	c.avail_out = sizeof (packed);
	if (otezip_deflateInit2 (&c, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK ||
		otezip_deflate (&c, Z_FINISH) != Z_STREAM_END) {
		puts ("FAIL: deflate");
		return 1;
	}
	otezip_deflateEnd (&c);
	z_stream d;
	memset (&d, 0, sizeof (d));
	d.next_in = packed;
	d.avail_in = (uInt)c.total_out;
	d.next_out = plain;
	d.avail_out = sizeof (plain);
	if (otezip_inflateInit2 (&d, -MAX_WBITS) != Z_OK || otezip_inflate (&d, Z_FINISH) != Z_STREAM_END ||
		d.total_out != sizeof (text) || memcmp (plain, text, sizeof (text)) != 0) {
		puts ("FAIL: inflate");
		return 1;
	}
	otezip_inflateEnd (&d);

	otezip_method_info info;
	if (otezip_method_info_at (0, &info) != 0 || otezip_method_from_string (info.name) != OTEZIP_METHOD_STORE) {
		puts ("FAIL: method table");
		return 1;
	}
	puts ("PASS: consumer");
	return 0;
}
