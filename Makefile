CC = gcc

CFLAGS ?= -Wall -Werror -Wextra -std=c11 -D_GNU_SOURCE
BUILD ?= debug
LIBS += -lm

# the parser library; everything else is demo/test code that links against it
LIB = libjstrm.a
LIB_SOURCES = jstrm.c jstrm_vectors.c
LIB_OBJECTS = $(LIB_SOURCES:%.c=%.o)

# the DOM library, built on libjstrm.a (link it first: -ljdom -ljstrm)
JDOM_LIB = libjdom.a
JDOM_SOURCES = jdom.c jdom_vectors.c
JDOM_OBJECTS = $(JDOM_SOURCES:%.c=%.o)
JDOM_HEADERS = jdom.h jdom_vectors.h jdom_impl.h jdom_alloc.h

# test/jstrm_cli: a jstrm client that echoes its input; JSONTestSuite runs it
CLI = jstrm_cli
CLI_SOURCES = test/jstrm_cli.c test/jstrm_cli_minimal.c test/jstrm_cli_flatten.c

# examples/: programs that show how to use the libraries
EXAMPLES = saxout

ifeq ($(BUILD),debug)
CFLAGS += -g
LDFLAGS += -g
else
ifeq ($(BUILD),release)
CFLAGS += -O3 -DNDEBUG
else
$(error Unknown BUILD type)
endif
endif

CLI_OBJECTS = $(CLI_SOURCES:%.c=%.o)
EXAMPLE_OBJECTS = $(EXAMPLES:%=examples/%.o)

.PHONY: all clean dots

all: $(LIB) $(JDOM_LIB) $(CLI) $(EXAMPLES) jdom_dump

dots: state.dot.pdf state.dot.png

# dot -O names its output after the input file: state.dot -> state.dot.png
%.dot.pdf: %.dot
	dot -O $< -Tpdf

%.dot.png: %.dot
	dot -O $< -Tpng

# export only what JSTRM_API/JDOM_API mark (jstrm_export.h), as on Windows;
# this matters once the objects go into a shared library
$(LIB_OBJECTS) $(JDOM_OBJECTS): CFLAGS += -fvisibility=hidden

$(LIB): $(LIB_OBJECTS)
	$(AR) rcs $@ $^

$(CLI_OBJECTS) tools/jdom_dump.o: tools/prog_util.h

# the examples and tools include the headers as a program would ("jstrm.h")
$(EXAMPLE_OBJECTS) tools/jdom_dump.o: CFLAGS += -I.

$(LIB_OBJECTS) $(CLI_OBJECTS) $(EXAMPLE_OBJECTS): jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

$(JDOM_LIB): $(JDOM_OBJECTS)
	$(AR) rcs $@ $^

$(JDOM_OBJECTS) tools/jdom_dump.o: $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

jdom_dump: tools/jdom_dump.o $(JDOM_LIB) $(LIB)
	$(CC) -o $@ $(LDFLAGS) $^ $(LIBS)

$(CLI): $(CLI_OBJECTS) $(LIB)
	$(CC) -o $@ $(LDFLAGS) $^ $(LIBS)

$(EXAMPLES): %: examples/%.o $(LIB)
	$(CC) -o $@ $(LDFLAGS) $^ $(LIBS)

# The test binary is always built with sanitizers, independent of BUILD.
SANITIZE = -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
TEST_SOURCES = test/jstrm_test.c jstrm.c jstrm_vectors.c
# route jstrm allocations through the test suite so it can simulate failures
TEST_ALLOC = -DJSTRM_MALLOC=test_malloc -DJSTRM_REALLOC=test_realloc -DJSTRM_FREE=test_free

jstrm_test: $(TEST_SOURCES) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h
	$(CC) $(CFLAGS) -g $(SANITIZE) $(TEST_ALLOC) -o $@ $(LDFLAGS) $(TEST_SOURCES) $(LIBS)

# the vector.h container macros, through int_vector
VECTOR_TEST_SOURCES = test/int_vector_test.c jstrm_vectors.c
int_vector_test: $(VECTOR_TEST_SOURCES) jstrm_vectors.h vector.h compatibility.h
	$(CC) $(CFLAGS) -g $(SANITIZE) -o $@ $(LDFLAGS) $(VECTOR_TEST_SOURCES) $(LIBS)

JDOM_TEST_SOURCES = test/jdom_test.c $(JDOM_SOURCES) jstrm.c jstrm_vectors.c

jdom_test: $(JDOM_TEST_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h
	$(CC) $(CFLAGS) -g $(SANITIZE) $(TEST_ALLOC) -o $@ $(LDFLAGS) $(JDOM_TEST_SOURCES) $(LIBS) -lm

.PHONY: test test-locale
test: int_vector_test jstrm_test jdom_test
	./int_vector_test
	./jstrm_test
	./jdom_test

# Run the tests again in a decimal-comma locale. The locale is compiled into a
# private directory with localedef, so no root access or installed locale is needed.
LOCALE_DIR = .locale
test-locale: jstrm_test
	test -d $(LOCALE_DIR)/de_DE.UTF-8 || \
		(mkdir -p $(LOCALE_DIR) && localedef -i de_DE -f UTF-8 $(LOCALE_DIR)/de_DE.UTF-8)
	LOCPATH=$(LOCALE_DIR) ./jstrm_test
	LOCPATH=$(LOCALE_DIR) ./jdom_test

# JSONTestSuite (https://github.com/nst/JSONTestSuite): make jsonts JSONTS=/path/to/it
# Runs a sanitizer build of jstrm_cli (its minimal client) the way the suite's
# run_tests.py does, with the default buffer size and with 1-byte reads, then
# runs jstrm_test over the same files to check chunk-size consistency.
JSONTS ?=
jstrm_cli_san: $(CLI_SOURCES) $(LIB_SOURCES) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h tools/prog_util.h
	$(CC) $(CFLAGS) -g $(SANITIZE) -o $@ $(LDFLAGS) $(CLI_SOURCES) $(LIB_SOURCES) $(LIBS)

jdom_dump_san: tools/jdom_dump.c $(JDOM_SOURCES) $(LIB_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h tools/prog_util.h
	$(CC) $(CFLAGS) -I. -g $(SANITIZE) -o $@ $(LDFLAGS) tools/jdom_dump.c $(JDOM_SOURCES) $(LIB_SOURCES) $(LIBS) -lm

# jdom must give the same results as jstrm (its default keeps duplicate keys),
# and jdom_test round-trips every file through the writer.
.PHONY: jsonts
jsonts: jstrm_cli_san jstrm_test jdom_dump_san jdom_test
	@test -d "$(JSONTS)/test_parsing" || \
		{ echo "set JSONTS to a JSONTestSuite checkout" >&2; exit 2; }
	PARSER=./jstrm_cli_san test/jsonts.sh $(JSONTS)
	PARSER=./jstrm_cli_san test/jsonts.sh $(JSONTS) -b 1
	./jstrm_test $(JSONTS)/test_parsing/*.json
	PARSER=./jdom_dump_san test/jsonts.sh $(JSONTS)
	PARSER=./jdom_dump_san test/jsonts.sh $(JSONTS) -b 1
	./jdom_test $(JSONTS)/test_parsing/*.json

# ABI check against the baseline in abi/ (needs CMake and libabigail's abidw
# and abidiff); abi-update records the current ABI as the baseline.
.PHONY: abi-check abi-update
abi-check:
	CC=$(CC) test/abi_check.sh

abi-update:
	CC=$(CC) test/abi_check.sh --update

# libFuzzer harness (see test/fuzz/fuzz_jstrm.c). Needs clang with libFuzzer:
#   make fuzz [FUZZ_TIME=seconds] [FUZZ_JOBS=n]   fuzz, keeping the corpus in .fuzz/
#       [FUZZ_SEEDS="files..."]                   extra JSON seeds (make_seeds.py has built-in ones), e.g.
#                                                 $(JSONTS)/test_parsing/*.json
#   make fuzz-replay                              rerun the corpus and crashes (any compiler)
FUZZ_CC ?= $(shell command -v clang 2>/dev/null || command -v clang-19 2>/dev/null || echo clang)
FUZZ_TIME ?= 60
FUZZ_JOBS ?= 1
FUZZ_SEEDS ?=
FUZZ_DIR = .fuzz
FUZZ_SOURCES = test/fuzz/fuzz_jstrm.c jstrm.c jstrm_vectors.c
FUZZ_ALLOC = -DJSTRM_MALLOC=fuzz_malloc -DJSTRM_REALLOC=fuzz_realloc -DJSTRM_FREE=fuzz_free
FUZZ_DEPS = $(FUZZ_SOURCES) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

fuzz_jstrm: $(FUZZ_DEPS)
	$(FUZZ_CC) -std=c11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=all $(FUZZ_ALLOC) -o $@ $(FUZZ_SOURCES)

fuzz_replay: $(FUZZ_DEPS)
	$(CC) $(CFLAGS) -g $(SANITIZE) -DFUZZ_REPLAY $(FUZZ_ALLOC) -o $@ $(FUZZ_SOURCES)

# the same for jdom: make fuzz-jdom, make fuzz-jdom-replay (corpus in .fuzz-jdom/)
JDOM_FUZZ_DIR = .fuzz-jdom
JDOM_FUZZ_SOURCES = test/fuzz/fuzz_jdom.c $(JDOM_SOURCES) jstrm.c jstrm_vectors.c
JDOM_FUZZ_DEPS = $(JDOM_FUZZ_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

fuzz_jdom: $(JDOM_FUZZ_DEPS)
	$(FUZZ_CC) -std=c11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=all $(FUZZ_ALLOC) -o $@ $(JDOM_FUZZ_SOURCES) -lm

fuzz_jdom_replay: $(JDOM_FUZZ_DEPS)
	$(CC) $(CFLAGS) -g $(SANITIZE) -DFUZZ_REPLAY $(FUZZ_ALLOC) -o $@ $(JDOM_FUZZ_SOURCES) -lm

# edits and writer options: make fuzz-jdom-edit, make fuzz-jdom-edit-replay (corpus in .fuzz-jdom-edit/)
EDIT_FUZZ_DIR = .fuzz-jdom-edit
EDIT_FUZZ_SOURCES = test/fuzz/fuzz_jdom_edit.c $(JDOM_SOURCES) jstrm.c jstrm_vectors.c
EDIT_FUZZ_DEPS = $(EDIT_FUZZ_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

fuzz_jdom_edit: $(EDIT_FUZZ_DEPS)
	$(FUZZ_CC) -std=c11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=all $(FUZZ_ALLOC) -o $@ $(EDIT_FUZZ_SOURCES) -lm

fuzz_jdom_edit_replay: $(EDIT_FUZZ_DEPS)
	$(CC) $(CFLAGS) -g $(SANITIZE) -DFUZZ_REPLAY $(FUZZ_ALLOC) -o $@ $(EDIT_FUZZ_SOURCES) -lm

.PHONY: fuzz fuzz-replay fuzz-jdom fuzz-jdom-replay fuzz-jdom-edit fuzz-jdom-edit-replay
fuzz: fuzz_jstrm
	mkdir -p $(FUZZ_DIR)/corpus $(FUZZ_DIR)/seeds $(FUZZ_DIR)/crashes
	test/fuzz/make_seeds.py $(FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	./fuzz_jstrm -dict=test/fuzz/json.dict -max_total_time=$(FUZZ_TIME) \
		-jobs=$(FUZZ_JOBS) -workers=$(FUZZ_JOBS) -artifact_prefix=$(FUZZ_DIR)/crashes/ \
		$(FUZZ_DIR)/corpus $(FUZZ_DIR)/seeds

fuzz-replay: fuzz_replay
	mkdir -p $(FUZZ_DIR)/seeds
	test/fuzz/make_seeds.py $(FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	find $(FUZZ_DIR) test/fuzz/regress -type f -print0 2>/dev/null | \
		xargs -0 -r ./fuzz_replay

fuzz-jdom: fuzz_jdom
	mkdir -p $(JDOM_FUZZ_DIR)/corpus $(JDOM_FUZZ_DIR)/seeds $(JDOM_FUZZ_DIR)/crashes
	test/fuzz/make_seeds.py $(JDOM_FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	./fuzz_jdom -dict=test/fuzz/json.dict -max_total_time=$(FUZZ_TIME) \
		-jobs=$(FUZZ_JOBS) -workers=$(FUZZ_JOBS) -artifact_prefix=$(JDOM_FUZZ_DIR)/crashes/ \
		$(JDOM_FUZZ_DIR)/corpus $(JDOM_FUZZ_DIR)/seeds

fuzz-jdom-replay: fuzz_jdom_replay
	mkdir -p $(JDOM_FUZZ_DIR)/seeds
	test/fuzz/make_seeds.py $(JDOM_FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	find $(JDOM_FUZZ_DIR) test/fuzz/regress-jdom -type f -print0 2>/dev/null | \
		xargs -0 -r ./fuzz_jdom_replay

fuzz-jdom-edit: fuzz_jdom_edit
	mkdir -p $(EDIT_FUZZ_DIR)/corpus $(EDIT_FUZZ_DIR)/crashes
	./fuzz_jdom_edit -max_total_time=$(FUZZ_TIME) -jobs=$(FUZZ_JOBS) -workers=$(FUZZ_JOBS) \
		-artifact_prefix=$(EDIT_FUZZ_DIR)/crashes/ $(EDIT_FUZZ_DIR)/corpus

fuzz-jdom-edit-replay: fuzz_jdom_edit_replay
	find $(EDIT_FUZZ_DIR) test/fuzz/regress-jdom-edit -type f -print0 2>/dev/null | \
		xargs -0 -r ./fuzz_jdom_edit_replay

# make install [PREFIX=/usr/local] [DESTDIR=staging]: the static libraries,
# headers (in include/jstrm), pkg-config files, and jdom_dump. Build with
# BUILD=release first for optimized libraries. CMake (CMakeLists.txt) also
# builds shared libraries and installs find_package files.
PREFIX ?= /usr/local
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
BINDIR ?= $(PREFIX)/bin
VERSION := $(shell sed -n 's/^\#define JSTRM_VERSION_STRING "\(.*\)"/\1/p' jstrm.h)
PUBLIC_HEADERS = jstrm.h jstrm_export.h vector.h compatibility.h jdom.h jdom_vectors.h

# (always regenerated: PREFIX may differ from the last install)
%.pc: %.pc.in FORCE
	sed -e 's|@PC_PREFIX@|$(PREFIX)|' -e 's|@PC_LIBDIR@|$(LIBDIR)|' \
		-e 's|@PC_INCLUDEDIR@|$(INCLUDEDIR)|' -e 's|@PC_VERSION@|$(VERSION)|g' \
		-e 's|@PC_LIBM@|-lm|' -e 's|@PC_CFLAGS@||' $< > $@

.PHONY: install uninstall FORCE
FORCE:
install: $(LIB) $(JDOM_LIB) jdom_dump jstrm.pc jdom.pc
	install -d $(DESTDIR)$(LIBDIR)/pkgconfig $(DESTDIR)$(INCLUDEDIR)/jstrm $(DESTDIR)$(BINDIR)
	install -m 644 $(LIB) $(JDOM_LIB) $(DESTDIR)$(LIBDIR)
	install -m 644 jstrm.pc jdom.pc $(DESTDIR)$(LIBDIR)/pkgconfig
	install -m 644 $(PUBLIC_HEADERS) $(DESTDIR)$(INCLUDEDIR)/jstrm
	install -m 755 jdom_dump $(DESTDIR)$(BINDIR)

uninstall:
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB) $(DESTDIR)$(LIBDIR)/$(JDOM_LIB)
	rm -f $(DESTDIR)$(LIBDIR)/pkgconfig/jstrm.pc $(DESTDIR)$(LIBDIR)/pkgconfig/jdom.pc
	rm -f $(addprefix $(DESTDIR)$(INCLUDEDIR)/jstrm/,$(PUBLIC_HEADERS))
	-rmdir $(DESTDIR)$(INCLUDEDIR)/jstrm
	rm -f $(DESTDIR)$(BINDIR)/jdom_dump

clean:
	-rm -f $(LIB) $(LIB_OBJECTS) $(CLI_OBJECTS) $(CLI) $(EXAMPLE_OBJECTS) $(EXAMPLES) int_vector_test jstrm_test jstrm_cli_san fuzz_jstrm fuzz_replay \
		$(JDOM_LIB) $(JDOM_OBJECTS) jdom_dump tools/jdom_dump.o jdom_test jdom_dump_san fuzz_jdom fuzz_jdom_replay \
		fuzz_jdom_edit fuzz_jdom_edit_replay jstrm.pc jdom.pc
