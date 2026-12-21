CC?=gcc
DESTDIR?=
PREFIX?=/usr/local
BINDIR?=$(PREFIX)/bin

# Objects, library, CLI and unit tests of each configuration live in $(O)
OTEZIP_ROOT=.
include mk/otezip.mk

all: otezip libotezip.$(EXT_AR)

# Convenience copies of the default configuration
otezip: $(OTEZIP_CLI)
	cp -f $< $@

libotezip.$(EXT_AR): $(OTEZIP_LIB)
	cp -f $< $@

# Library and CLI of the configuration in $(O), without the root copies
lib: $(OTEZIP_LIB)
cli: $(OTEZIP_CLI)

mall:
	meson build && ninja -C build
	# Ensure a convenient top-level binary exists for quick invocation
	cp -f build/otezip ./otezip

install: otezip
	mkdir -p $(DESTDIR)$(BINDIR)
	cp -f otezip $(DESTDIR)$(BINDIR)/otezip

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/otezip

test:
	$(MAKE) -C test O=$(O)

# Tests under ASan and UBSan in their own directory; undefined behavior aborts
SAN_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=undefined
test2:
	UBSAN_OPTIONS=halt_on_error=1 $(MAKE) -C test O=$(abspath out/san) CFLAGS="$(SAN_FLAGS) $(CFLAGS)"

# Optional real 4 GiB round trips with Python zipfile
test-zip64-large: $(OTEZIP_CLI)
	python3 test/test_zip64_large.py "$(OTEZIP_CLI)"

# Each OTEZIP_ENABLE_* switch off, STORE-only and default, built with -Werror
test-features:
	sh test/test_features.sh

asan: clean
	meson build -Db_sanitize=address && ninja -C build
	cp -f build/otezip ./otezip
	cp -f build/libotezip.$(EXT_AR) ./libotezip.$(EXT_AR)

clean:
	rm -rf build out otezip libotezip.$(EXT_AR) src/lib/otezip.o

fmt indent:
	find . -path ./src/lib/brotli -prune -o -name "*.c" -exec clang-format-radare2 -i {} \;

.PHONY: all lib cli mall clean install uninstall test test2 test-features test-zip64-large asan fmt-indent
