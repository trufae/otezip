# Runs the unit and integration tests for the configuration in $(O)
OTEZIP_ROOT=$(abspath ..)
include ../mk/otezip.mk

all: $(OTEZIP_CLI)
	$(MAKE) -C unit run O=$(O)
	@rm -rf tmp
	@OTEZIP=$(OTEZIP_CLI) sh test.sh
	@rm -rf tmp

clean:
	rm -rf tmp

.PHONY: all clean
