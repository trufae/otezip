# Runs the unit, consumer and integration tests for the configuration in $(O)
OTEZIP_ROOT=$(abspath ..)
include ../mk/otezip.mk

CXX ?= c++
C_ONLY_FLAGS = -std=%
CONSUMER = $(O)/consumer

all: $(OTEZIP_CLI) consumer
	$(MAKE) -C unit run O=$(O)
	@rm -rf tmp
	@OTEZIP=$(OTEZIP_CLI) sh test.sh
	@rm -rf tmp

# Downstream clients of the public headers and library, in C99 and C++.
# <otezip/zip.h> resolves from src/include; bare <zip.h> and <zlib.h> only
# from the explicit compatibility path src/include/otezip.
consumer: $(OTEZIP_LIB)
	@sh consumer/check_symbols.sh
	@sh check_exports.sh $(OTEZIP_LIB)
	@mkdir -p $(CONSUMER)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(OTEZIP_ROOT)/src/include -o $(CONSUMER)/client_c consumer/client.c $(OTEZIP_LIB) $(LDFLAGS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DOTEZIP_BARE_INCLUDES -I$(OTEZIP_ROOT)/src/include/otezip \
		-o $(CONSUMER)/client_bare consumer/client.c $(OTEZIP_LIB) $(LDFLAGS)
	$(CXX) $(CPPFLAGS) $(filter-out $(C_ONLY_FLAGS),$(CFLAGS)) -I$(OTEZIP_ROOT)/src/include \
		-o $(CONSUMER)/client_cpp consumer/client.cpp $(OTEZIP_LIB) $(LDFLAGS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DOTEZIP_ZLIB_NO_LEGACY_NAMES -I$(OTEZIP_ROOT)/src/include \
		-o $(CONSUMER)/client_no_aliases consumer/client.c $(OTEZIP_LIB) $(LDFLAGS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(OTEZIP_ROOT)/src/include -o $(CONSUMER)/shadow consumer/shadow.c
	@$(CONSUMER)/client_c && $(CONSUMER)/client_bare && $(CONSUMER)/client_cpp && $(CONSUMER)/client_no_aliases

clean:
	rm -rf tmp

.PHONY: all clean consumer
