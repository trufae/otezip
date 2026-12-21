# Unit tests for the configuration in $(O). Binaries go to $(O)/unit, and
# compiler dependency files rebuild only the tests that include an edit.
OTEZIP_ROOT = $(abspath ../..)
include ../../mk/otezip.mk

U = $(O)/unit

# Tests that #include the sources they exercise
STANDALONE = test_mzip_deflate test_lzma test_zstd test_lzfse test_deflate_reserved \
	test_deflate_dynhdr test_deflate_distance test_deflate_tail test_lzma_stream test_lzfse_bounds \
	test_deflate_stored test_crc32
# Fault-injection tests that wrap libc calls around their own copy of otezip.c.
# They share the configuration's Brotli object, which they do not exercise.
FAULT = test_source_oom test_append_transaction
# Tests linked against the configuration's library
LIBRARY = test_zip64 test_empty_zip test_zipbomb test_append_badzip test_zip_overlap test_short_deflate \
	test_set_file_compression test_stream_read test_apple_lzfse test_brotli
TESTS = test_deflate $(STANDALONE) $(FAULT) $(LIBRARY)

all: $(addprefix $(U)/,$(TESTS))

$(U):
	@mkdir -p $@

# Checks system zlib against the reference implementation
$(U)/test_deflate: test_deflate.c $(OTEZIP_STAMP) | $(U)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(OTEZIP_DEPFLAGS) -MF $@.d -o $@ $< $(LDFLAGS) -lz

$(addprefix $(U)/,$(STANDALONE)): $(U)/%: %.c $(OTEZIP_STAMP) | $(U)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(OTEZIP_DEPFLAGS) -MF $@.d $(OTEZIP_INC) -o $@ $< $(LDFLAGS)

$(addprefix $(U)/,$(FAULT)): $(U)/%: %.c $(O)/otezip_brotli.o $(OTEZIP_STAMP) | $(U)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(OTEZIP_DEPFLAGS) -MF $@.d $(OTEZIP_INC) -DOTEZIP_BROTLI_SEPARATE -o $@ $< $(O)/otezip_brotli.o $(LDFLAGS)

$(addprefix $(U)/,$(LIBRARY)): $(U)/%: %.c $(OTEZIP_LIB) $(OTEZIP_STAMP) | $(U)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(OTEZIP_DEPFLAGS) -MF $@.d -D_DEFAULT_SOURCE $(OTEZIP_INC) -o $@ $< $(OTEZIP_LIB) $(LDFLAGS)

-include $(wildcard $(U)/*.d)

clean:
	rm -rf $(U)

# Known bugs are expected inside the tests (see xfail.h): only the recorded
# outcome passes, and each one is listed. Logs of failing tests are kept.
run: all
	@failed=0; \
	for t in $(TESTS); do \
		if $(U)/$$t > $(U)/$$t.log 2>&1; then \
			echo "PASS  $$t"; \
			grep '^XFAIL' $(U)/$$t.log | sed 's/^/      /'; \
			rm -f $(U)/$$t.log; \
		else \
			echo "FAIL  $$t (log: $(U)/$$t.log)"; cat $(U)/$$t.log; failed=1; \
		fi; \
	done; \
	exit $$failed

.PHONY: all clean run
