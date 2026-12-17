#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* Include LZMA implementation */
#define OTEZIP_ENABLE_LZMA 1
#include "../../src/lib/lzma.inc.c"
#include "xfail.h"

/* Simple test to compress and decompress data using LZMA */
int test_lzma_compress_decompress() {
	const char *test_data = "Hello, this is a test of LZMA compression and decompression. "
				"This should verify the basic functionality of our minimal LZMA implementation.";
	const size_t data_len = strlen (test_data);
	uint8_t compressed[1024] = { 0 };
	uint8_t decompressed[1024] = { 0 };

	/* Compress with our LZMA implementation */
	z_stream c_strm = { 0 };

	if (lzmaInit (&c_strm, Z_DEFAULT_COMPRESSION) != Z_OK) {
		printf ("lzmaInit failed\n");
		FAIL_AT ("lzmaInit", -1);
		return 1;
	}

	c_strm.next_in = (uint8_t *)test_data;
	c_strm.avail_in = data_len;
	c_strm.next_out = compressed;
	c_strm.avail_out = sizeof (compressed);

	/* Compress in a single step */
	int compress_result = lzmaCompress (&c_strm, Z_FINISH);
	if (compress_result != Z_STREAM_END) {
		printf ("lzmaCompress failed with result %d\n", compress_result);
		FAIL_AT ("lzmaCompress", compress_result);
		lzmaEnd (&c_strm);
		return 1;
	}

	size_t compressed_len = c_strm.total_out;
	lzmaEnd (&c_strm);

	printf ("Original data size: %zu bytes\n", data_len);
	printf ("Compressed data size: %zu bytes\n", compressed_len);

	/* Now decompress */
	z_stream d_strm = { 0 };

	if (lzmaDecompressInit (&d_strm) != Z_OK) {
		printf ("lzmaDecompressInit failed\n");
		FAIL_AT ("lzmaDecompressInit", -1);
		return 1;
	}

	d_strm.next_in = compressed;
	d_strm.avail_in = compressed_len;
	d_strm.next_out = decompressed;
	d_strm.avail_out = sizeof (decompressed);

	/* Decompress in a single step */
	int decompress_result = lzmaDecompress (&d_strm, Z_FINISH);
	if (decompress_result != Z_STREAM_END) {
		printf ("lzmaDecompress failed with result %d\n", decompress_result);
		FAIL_AT ("lzmaDecompress", decompress_result);
		lzmaDecompressEnd (&d_strm);
		return 1;
	}

	size_t decompressed_len = d_strm.total_out;
	lzmaDecompressEnd (&d_strm);

	printf ("Decompressed data size: %zu bytes\n", decompressed_len);
	printf ("Decompressed data: %s\n", decompressed);

	/* Verify decompressed data matches original */
	if (decompressed_len != data_len || memcmp (decompressed, test_data, data_len) != 0) {
		printf ("ERROR: Decompressed data does not match original!\n");
		FAIL_AT ("verify", 0);
		return 1;
	}

	printf ("TEST PASSED: LZMA Compression and decompression successful.\n");
	return 0;
}

/* Test with larger data to ensure proper block handling */
int test_lzma_large_data() {
	/* Generate a larger test string with repeated pattern */
	size_t test_size = 10000;
	char *test_data = malloc (test_size + 1);
	if (!test_data) {
		printf ("Memory allocation failed\n");
		FAIL_AT ("malloc", 0);
		return 1;
	}

	/* Fill with repeating pattern */
	for (size_t i = 0; i < test_size; i++) {
		test_data[i] = 'A' + (i % 26);
	}
	test_data[test_size] = '\0';

	/* Allocate buffers */
	uint8_t *compressed = malloc (test_size * 2);
	uint8_t *decompressed = malloc (test_size + 100);

	if (!compressed || !decompressed) {
		printf ("Memory allocation failed\n");
		FAIL_AT ("malloc", 0);
		free (test_data);
		free (compressed);
		free (decompressed);
		return 1;
	}

	/* Compress */
	z_stream c_strm = { 0 };

	if (lzmaInit (&c_strm, Z_DEFAULT_COMPRESSION) != Z_OK) {
		printf ("lzmaInit failed\n");
		FAIL_AT ("lzmaInit", -1);
		free (test_data);
		free (compressed);
		free (decompressed);
		return 1;
	}

	c_strm.next_in = (uint8_t *)test_data;
	c_strm.avail_in = test_size;
	c_strm.next_out = compressed;
	c_strm.avail_out = test_size * 2;

	int compress_result = lzmaCompress (&c_strm, Z_FINISH);
	if (compress_result != Z_STREAM_END) {
		printf ("lzmaCompress failed with result %d\n", compress_result);
		FAIL_AT ("lzmaCompress", compress_result);
		lzmaEnd (&c_strm);
		free (test_data);
		free (compressed);
		free (decompressed);
		return 1;
	}

	size_t compressed_len = c_strm.total_out;
	lzmaEnd (&c_strm);

	printf ("Large test: Original size: %zu bytes, Compressed size: %zu bytes\n",
		test_size,
		compressed_len);

	/* Decompress */
	z_stream d_strm = { 0 };

	if (lzmaDecompressInit (&d_strm) != Z_OK) {
		printf ("lzmaDecompressInit failed\n");
		FAIL_AT ("lzmaDecompressInit", -1);
		free (test_data);
		free (compressed);
		free (decompressed);
		return 1;
	}

	d_strm.next_in = compressed;
	d_strm.avail_in = compressed_len;
	d_strm.next_out = decompressed;
	d_strm.avail_out = test_size + 100;

	int decompress_result = lzmaDecompress (&d_strm, Z_FINISH);
	if (decompress_result != Z_STREAM_END) {
		printf ("lzmaDecompress failed with result %d\n", decompress_result);
		FAIL_AT ("lzmaDecompress", decompress_result);
		lzmaDecompressEnd (&d_strm);
		free (test_data);
		free (compressed);
		free (decompressed);
		return 1;
	}

	size_t decompressed_len = d_strm.total_out;
	lzmaDecompressEnd (&d_strm);

	/* Verify result */
	if (decompressed_len != test_size || memcmp (decompressed, test_data, test_size) != 0) {
		printf ("ERROR: Large data test failed - decompressed data does not match original!\n");
		FAIL_AT ("verify", 0);
		free (test_data);
		free (compressed);
		free (decompressed);
		return 1;
	}

	printf ("TEST PASSED: LZMA large data compression and decompression successful.\n");

	free (test_data);
	free (compressed);
	free (decompressed);
	return 0;
}

int main(int argc, char *argv[]) {
	(void)argc;
	(void)argv;
	int failed = 0;

	printf ("Running LZMA basic test...\n");
	xfail_reset ();
	failed |= expect_pass ("lzma basic", test_lzma_compress_decompress ());

	printf ("\nRunning LZMA large data test...\n");
	xfail_reset ();
	/* Each single literal costs three bytes, so 10,000 cycling letters do
	 * not fit in 20,000 bytes (BUGSTODO #33, TODO L1). */
	failed |= expect_failure ("lzma large", test_lzma_large_data (),
		"lzmaCompress", Z_BUF_ERROR, "BUGSTODO #33");

	return failed;
}
