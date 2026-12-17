# Shared rules for building one OTEZIP configuration into $(O).
#
# Set OTEZIP_ROOT to the repository root before including. Each output
# directory holds one configuration (for example out/default or out/san):
# its objects, library, CLI and unit tests. Changing CC, CFLAGS or LDFLAGS
# for a directory rebuilds it, and compiler dependency files limit rebuilds
# to the objects that include an edited file.

# Including makefiles keep their own all target as the default
.DEFAULT_GOAL := all

CFLAGS ?= -O2 -Wall -Wextra -std=c99
LDFLAGS ?=
# Feature switches, e.g. CPPFLAGS=-DOTEZIP_ENABLE_ZSTD=0 (see config.h)
CPPFLAGS ?=
AR ?= ar
RANLIB ?= ranlib
EXT_AR ?= a
# Absolute paths keep dependency files valid from every including makefile
override OTEZIP_ROOT := $(abspath $(OTEZIP_ROOT))
O ?= $(OTEZIP_ROOT)/out/default
override O := $(abspath $(O))

OTEZIP_INC = -I$(OTEZIP_ROOT)/src/include
OTEZIP_DEPFLAGS = -MMD -MP
OTEZIP_LIB = $(O)/libotezip.$(EXT_AR)
OTEZIP_CLI = $(O)/otezip
OTEZIP_STAMP = $(O)/flags

# Rewritten at parse time only when the flags change, so it dates the
# configuration and dry runs (make -n) still show exactly what would rebuild
OTEZIP_FLAGS_LINE = $(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS)
$(shell mkdir -p $(O) && printf '%s\n' "$(OTEZIP_FLAGS_LINE)" | cmp -s - $(OTEZIP_STAMP) || \
	printf '%s\n' "$(OTEZIP_FLAGS_LINE)" > $(OTEZIP_STAMP))

# Brotli is a separate object; single-file builds of otezip.c include it
$(O)/otezip.o: $(OTEZIP_ROOT)/src/lib/otezip.c $(OTEZIP_STAMP)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(OTEZIP_DEPFLAGS) -fPIC -DOTEZIP_BROTLI_SEPARATE $(OTEZIP_INC) -c $< -o $@

$(O)/otezip_brotli.o: $(OTEZIP_ROOT)/src/lib/brotli/otezip_brotli.c $(OTEZIP_STAMP)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(OTEZIP_DEPFLAGS) -fPIC -DOTEZIP_BROTLI_SEPARATE -c $< -o $@

$(O)/main.o: $(OTEZIP_ROOT)/src/main.c $(OTEZIP_STAMP)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(OTEZIP_DEPFLAGS) $(OTEZIP_INC) -c $< -o $@

$(OTEZIP_LIB): $(O)/otezip.o $(O)/otezip_brotli.o
	rm -f $@
	$(AR) rc $@ $^
	$(RANLIB) $@

$(OTEZIP_CLI): $(O)/main.o $(OTEZIP_LIB)
	$(CC) $(CFLAGS) -o $@ $(O)/main.o $(OTEZIP_LIB) $(LDFLAGS)

-include $(wildcard $(O)/*.d)
