CC = gcc

CFLAGS ?= -Wall -Werror -Wextra -std=c11 -D_GNU_SOURCE
BUILD ?= debug
LIBS += -lm

# Everything built goes under out/ (as CMake's presets do, in out/build/):
# B holds this build type's libraries and programs, with objects in B/obj.
OUT = out
B ?= $(OUT)/make/$(BUILD)
OBJ = $(B)/obj

# the parser library; everything else is demo/test code that links against it
LIB = $(B)/libjstrm.a
LIB_SOURCES = jstrm.c jstrm_vectors.c
LIB_OBJECTS = $(LIB_SOURCES:%.c=$(OBJ)/%.o)

# the DOM library, built on libjstrm.a (link it first: -ljdom -ljstrm)
JDOM_LIB = $(B)/libjdom.a
JDOM_SOURCES = jdom.c jdom_vectors.c
JDOM_OBJECTS = $(JDOM_SOURCES:%.c=$(OBJ)/%.o)
JDOM_HEADERS = jdom.h jdom_impl.h jdom_alloc.h

# test/jstrm_cli: a jstrm client that echoes its input; JSONTestSuite runs it
CLI_SOURCES = test/jstrm_cli.c test/jstrm_cli_minimal.c test/jstrm_cli_flatten.c
CLI_OBJECTS = $(CLI_SOURCES:%.c=$(OBJ)/%.o)

# tools/jdom_dump: the installed program
DUMP_OBJECTS = $(OBJ)/tools/jdom_dump.o

# examples/: programs that show how to use the libraries, with jstrm or jdom
JSTRM_EXAMPLES = saxout ghruns_jstrm echo_jstrm
JDOM_EXAMPLES = ghruns_jdom echo_jdom sse_jdom
EXAMPLES = $(JSTRM_EXAMPLES) $(JDOM_EXAMPLES)
EXAMPLE_OBJECTS = $(EXAMPLES:%=$(OBJ)/examples/%.o)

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

# Every program, by name: "make jdom_dump" builds $(B)/jdom_dump.
PROGRAMS = jstrm_cli jdom_dump $(EXAMPLES) int_vector_test jstrm_test jdom_test \
	jstrm_cli_san jdom_dump_san fuzz_jstrm fuzz_replay fuzz_jdom fuzz_jdom_replay \
	fuzz_jdom_edit fuzz_jdom_edit_replay

.PHONY: all clean dots $(PROGRAMS)

all: $(LIB) $(JDOM_LIB) $(B)/jstrm_cli $(EXAMPLES:%=$(B)/%) $(B)/jdom_dump

$(PROGRAMS): %: $(B)/%

# make dots: the state machine diagram, in out/
dots: $(OUT)/state.dot.pdf $(OUT)/state.dot.png

$(OUT)/state.dot.%: state.dot
	@mkdir -p $(@D)
	dot -T$* -o $@ $<

$(OBJ)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c -o $@ $<

# export only what JSTRM_API/JDOM_API mark (jstrm_export.h), as on Windows;
# this matters once the objects go into a shared library
$(LIB_OBJECTS) $(JDOM_OBJECTS): CFLAGS += -fvisibility=hidden

$(LIB): $(LIB_OBJECTS)
	$(AR) rcs $@ $^

$(CLI_OBJECTS) $(DUMP_OBJECTS): tools/prog_util.h

# the examples and tools include the headers as a program would ("jstrm.h")
$(EXAMPLE_OBJECTS) $(DUMP_OBJECTS): CFLAGS += -I.

$(LIB_OBJECTS) $(CLI_OBJECTS) $(EXAMPLE_OBJECTS): jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

$(JDOM_LIB): $(JDOM_OBJECTS)
	$(AR) rcs $@ $^

$(JDOM_OBJECTS) $(DUMP_OBJECTS): $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

$(B)/jdom_dump: $(DUMP_OBJECTS) $(JDOM_LIB) $(LIB)
	$(CC) -o $@ $(LDFLAGS) $^ $(LIBS)

$(B)/jstrm_cli: $(CLI_OBJECTS) $(LIB)
	$(CC) -o $@ $(LDFLAGS) $^ $(LIBS)

$(JSTRM_EXAMPLES:%=$(B)/%): $(B)/%: $(OBJ)/examples/%.o $(LIB)
	$(CC) -o $@ $(LDFLAGS) $^ $(LIBS)

$(JDOM_EXAMPLES:%=$(B)/%): $(B)/%: $(OBJ)/examples/%.o $(JDOM_LIB) $(LIB)
	$(CC) -o $@ $(LDFLAGS) $^ $(LIBS)

$(JDOM_EXAMPLES:%=$(OBJ)/examples/%.o): $(JDOM_HEADERS)

# The test binary is always built with sanitizers, independent of BUILD.
SANITIZE = -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all
TEST_SOURCES = test/jstrm_test.c jstrm.c jstrm_vectors.c
# route jstrm allocations through the test suite so it can simulate failures
TEST_ALLOC = -DJSTRM_MALLOC=test_malloc -DJSTRM_REALLOC=test_realloc -DJSTRM_FREE=test_free

$(B)/jstrm_test: $(TEST_SOURCES) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -g $(SANITIZE) $(TEST_ALLOC) -o $@ $(LDFLAGS) $(TEST_SOURCES) $(LIBS)

# the vector.h container macros, through int_vector
VECTOR_TEST_SOURCES = test/int_vector_test.c jstrm_vectors.c
$(B)/int_vector_test: $(VECTOR_TEST_SOURCES) jstrm_vectors.h vector.h compatibility.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -g $(SANITIZE) -o $@ $(LDFLAGS) $(VECTOR_TEST_SOURCES) $(LIBS)

JDOM_TEST_SOURCES = test/jdom_test.c $(JDOM_SOURCES) jstrm.c jstrm_vectors.c

$(B)/jdom_test: $(JDOM_TEST_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -g $(SANITIZE) $(TEST_ALLOC) -o $@ $(LDFLAGS) $(JDOM_TEST_SOURCES) $(LIBS) -lm

.PHONY: test test-locale
test: $(B)/int_vector_test $(B)/jstrm_test $(B)/jdom_test $(B)/ghruns_jstrm $(B)/ghruns_jdom \
	$(B)/echo_jstrm $(B)/echo_jdom $(B)/sse_jdom
	$(B)/int_vector_test
	$(B)/jstrm_test
	$(B)/jdom_test
	$(B)/ghruns_jstrm head_branch=main event=push examples/ghruns.json 2>&1 | grep '2 of 8 runs shown'
	$(B)/ghruns_jdom head_branch=main event=push examples/ghruns.json 2>&1 | grep '2 of 8 runs shown'
	$(B)/ghruns_jstrm examples/ghruns.json > $(B)/ghruns_jstrm.out
	$(B)/ghruns_jdom examples/ghruns.json > $(B)/ghruns_jdom.out
	cmp $(B)/ghruns_jstrm.out $(B)/ghruns_jdom.out
	for p in echo_jstrm echo_jdom; do \
	  $(B)/$$p examples/echo.json | cmp - examples/echo.expected && \
	  $(B)/$$p examples/echo.expected | cmp - examples/echo.expected && \
	  ! $(B)/$$p examples/$$p.c 2>/dev/null || exit 1; \
	done
	$(B)/sse_jdom examples/sse_chat.txt | cmp - examples/sse_chat.expected
	$(B)/sse_jdom -e response.output_text.delta -p .delta examples/sse_responses.txt | \
	  cmp - examples/sse_responses.expected
	printf 'data: {"choices":[{"delta":{"content":"a"}}]}\r\n\r\ndata: {"choices":[{"delta":{"content":"b"}}]}\r\r' | \
	  $(B)/sse_jdom | grep -qx ab
	! $(B)/sse_jdom test/sse_bad_event.txt 2>/dev/null

# Run the tests again in a decimal-comma locale. The locale is compiled into a
# private directory with localedef, so no root access or installed locale is needed.
LOCALE_DIR = $(OUT)/locale
test-locale: $(B)/jstrm_test $(B)/jdom_test
	test -d $(LOCALE_DIR)/de_DE.UTF-8 || \
		(mkdir -p $(LOCALE_DIR) && localedef -i de_DE -f UTF-8 $(LOCALE_DIR)/de_DE.UTF-8)
	LOCPATH=$(LOCALE_DIR) $(B)/jstrm_test
	LOCPATH=$(LOCALE_DIR) $(B)/jdom_test

# JSONTestSuite (https://github.com/nst/JSONTestSuite): make jsonts JSONTS=/path/to/it
# Runs a sanitizer build of jstrm_cli (its minimal client) the way the suite's
# run_tests.py does, with the default buffer size and with 1-byte reads, then
# runs jstrm_test over the same files to check chunk-size consistency.
JSONTS ?=
$(B)/jstrm_cli_san: $(CLI_SOURCES) $(LIB_SOURCES) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h tools/prog_util.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -g $(SANITIZE) -o $@ $(LDFLAGS) $(CLI_SOURCES) $(LIB_SOURCES) $(LIBS)

$(B)/jdom_dump_san: tools/jdom_dump.c $(JDOM_SOURCES) $(LIB_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h tools/prog_util.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -I. -g $(SANITIZE) -o $@ $(LDFLAGS) tools/jdom_dump.c $(JDOM_SOURCES) $(LIB_SOURCES) $(LIBS) -lm

# jdom must give the same results as jstrm (its default keeps duplicate keys),
# and jdom_test round-trips every file through the writer.
.PHONY: jsonts
jsonts: $(B)/jstrm_cli_san $(B)/jstrm_test $(B)/jdom_dump_san $(B)/jdom_test
	@test -d "$(JSONTS)/test_parsing" || \
		{ echo "set JSONTS to a JSONTestSuite checkout" >&2; exit 2; }
	PARSER=$(B)/jstrm_cli_san test/jsonts.sh $(JSONTS)
	PARSER=$(B)/jstrm_cli_san test/jsonts.sh $(JSONTS) -b 1
	$(B)/jstrm_test $(JSONTS)/test_parsing/*.json
	PARSER=$(B)/jdom_dump_san test/jsonts.sh $(JSONTS)
	PARSER=$(B)/jdom_dump_san test/jsonts.sh $(JSONTS) -b 1
	$(B)/jdom_test $(JSONTS)/test_parsing/*.json

# ABI check against the baseline in abi/ (needs CMake and libabigail's abidw
# and abidiff); abi-update records the current ABI as the baseline.
.PHONY: abi-check abi-update
abi-check:
	CC=$(CC) test/abi_check.sh

abi-update:
	CC=$(CC) test/abi_check.sh --update

# libFuzzer harness (see test/fuzz/fuzz_jstrm.c). Needs clang with libFuzzer:
#   make fuzz [FUZZ_TIME=seconds] [FUZZ_JOBS=n]   fuzz, keeping the corpus in out/fuzz/jstrm/
#       [FUZZ_SEEDS="files..."]                   extra JSON seeds (make_seeds.py has built-in ones), e.g.
#                                                 $(JSONTS)/test_parsing/*.json
#   make fuzz-replay                              rerun the corpus and crashes (any compiler)
FUZZ_CC ?= $(shell command -v clang 2>/dev/null || command -v clang-19 2>/dev/null || echo clang)
FUZZ_TIME ?= 60
FUZZ_JOBS ?= 1
FUZZ_SEEDS ?=
FUZZ_DIR = $(OUT)/fuzz/jstrm
FUZZ_SOURCES = test/fuzz/fuzz_jstrm.c jstrm.c jstrm_vectors.c
FUZZ_ALLOC = -DJSTRM_MALLOC=fuzz_malloc -DJSTRM_REALLOC=fuzz_realloc -DJSTRM_FREE=fuzz_free
FUZZ_DEPS = $(FUZZ_SOURCES) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

$(B)/fuzz_jstrm: $(FUZZ_DEPS)
	@mkdir -p $(@D)
	$(FUZZ_CC) -std=c11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=all $(FUZZ_ALLOC) -o $@ $(FUZZ_SOURCES)

$(B)/fuzz_replay: $(FUZZ_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -g $(SANITIZE) -DFUZZ_REPLAY $(FUZZ_ALLOC) -o $@ $(FUZZ_SOURCES)

# the same for jdom: make fuzz-jdom, make fuzz-jdom-replay (corpus in out/fuzz/jdom/)
JDOM_FUZZ_DIR = $(OUT)/fuzz/jdom
JDOM_FUZZ_SOURCES = test/fuzz/fuzz_jdom.c $(JDOM_SOURCES) jstrm.c jstrm_vectors.c
JDOM_FUZZ_DEPS = $(JDOM_FUZZ_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

$(B)/fuzz_jdom: $(JDOM_FUZZ_DEPS)
	@mkdir -p $(@D)
	$(FUZZ_CC) -std=c11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=all $(FUZZ_ALLOC) -o $@ $(JDOM_FUZZ_SOURCES) -lm

$(B)/fuzz_jdom_replay: $(JDOM_FUZZ_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -g $(SANITIZE) -DFUZZ_REPLAY $(FUZZ_ALLOC) -o $@ $(JDOM_FUZZ_SOURCES) -lm

# edits and writer options: make fuzz-jdom-edit, make fuzz-jdom-edit-replay (corpus in out/fuzz/jdom-edit/)
EDIT_FUZZ_DIR = $(OUT)/fuzz/jdom-edit
EDIT_FUZZ_SOURCES = test/fuzz/fuzz_jdom_edit.c $(JDOM_SOURCES) jstrm.c jstrm_vectors.c
EDIT_FUZZ_DEPS = $(EDIT_FUZZ_SOURCES) $(JDOM_HEADERS) jstrm.h jstrm_impl.h jstrm_export.h jstrm_vectors.h jstrm_alloc.h vector.h compatibility.h

$(B)/fuzz_jdom_edit: $(EDIT_FUZZ_DEPS)
	@mkdir -p $(@D)
	$(FUZZ_CC) -std=c11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
		-fno-sanitize-recover=all $(FUZZ_ALLOC) -o $@ $(EDIT_FUZZ_SOURCES) -lm

$(B)/fuzz_jdom_edit_replay: $(EDIT_FUZZ_DEPS)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -g $(SANITIZE) -DFUZZ_REPLAY $(FUZZ_ALLOC) -o $@ $(EDIT_FUZZ_SOURCES) -lm

.PHONY: fuzz fuzz-replay fuzz-jdom fuzz-jdom-replay fuzz-jdom-edit fuzz-jdom-edit-replay
# The fuzzers run from inside their corpus directory, where libFuzzer
# writes its fuzz-N.log files.
fuzz: $(B)/fuzz_jstrm
	mkdir -p $(FUZZ_DIR)/corpus $(FUZZ_DIR)/seeds $(FUZZ_DIR)/crashes
	test/fuzz/make_seeds.py $(FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	cd $(FUZZ_DIR) && $(abspath $(B)/fuzz_jstrm) -dict=$(abspath test/fuzz/json.dict) \
		-max_total_time=$(FUZZ_TIME) -jobs=$(FUZZ_JOBS) -workers=$(FUZZ_JOBS) \
		-artifact_prefix=crashes/ corpus seeds

fuzz-replay: $(B)/fuzz_replay
	mkdir -p $(FUZZ_DIR)/seeds
	test/fuzz/make_seeds.py $(FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	find $(FUZZ_DIR) test/fuzz/regress -type f -print0 2>/dev/null | \
		xargs -0 -r $(B)/fuzz_replay

fuzz-jdom: $(B)/fuzz_jdom
	mkdir -p $(JDOM_FUZZ_DIR)/corpus $(JDOM_FUZZ_DIR)/seeds $(JDOM_FUZZ_DIR)/crashes
	test/fuzz/make_seeds.py $(JDOM_FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	cd $(JDOM_FUZZ_DIR) && $(abspath $(B)/fuzz_jdom) -dict=$(abspath test/fuzz/json.dict) \
		-max_total_time=$(FUZZ_TIME) -jobs=$(FUZZ_JOBS) -workers=$(FUZZ_JOBS) \
		-artifact_prefix=crashes/ corpus seeds

fuzz-jdom-replay: $(B)/fuzz_jdom_replay
	mkdir -p $(JDOM_FUZZ_DIR)/seeds
	test/fuzz/make_seeds.py $(JDOM_FUZZ_DIR)/seeds $(FUZZ_SEEDS)
	find $(JDOM_FUZZ_DIR) test/fuzz/regress-jdom -type f -print0 2>/dev/null | \
		xargs -0 -r $(B)/fuzz_jdom_replay

fuzz-jdom-edit: $(B)/fuzz_jdom_edit
	mkdir -p $(EDIT_FUZZ_DIR)/corpus $(EDIT_FUZZ_DIR)/crashes
	cd $(EDIT_FUZZ_DIR) && $(abspath $(B)/fuzz_jdom_edit) -max_total_time=$(FUZZ_TIME) \
		-jobs=$(FUZZ_JOBS) -workers=$(FUZZ_JOBS) -artifact_prefix=crashes/ corpus

fuzz-jdom-edit-replay: $(B)/fuzz_jdom_edit_replay
	find $(EDIT_FUZZ_DIR) test/fuzz/regress-jdom-edit -type f -print0 2>/dev/null | \
		xargs -0 -r $(B)/fuzz_jdom_edit_replay

# make install [PREFIX=/usr/local] [DESTDIR=staging]: the static libraries,
# headers (in include/jstrm), pkg-config files, and jdom_dump. Build with
# BUILD=release first for optimized libraries. CMake (CMakeLists.txt) also
# builds shared libraries and installs find_package files.
PREFIX ?= /usr/local
LIBDIR ?= $(PREFIX)/lib
INCLUDEDIR ?= $(PREFIX)/include
BINDIR ?= $(PREFIX)/bin
VERSION := $(shell sed -n 's/^\#define JSTRM_VERSION_STRING "\(.*\)"/\1/p' jstrm.h)
PUBLIC_HEADERS = jstrm.h jstrm_export.h jdom.h

# (always regenerated: PREFIX may differ from the last install)
$(B)/%.pc: %.pc.in FORCE
	@mkdir -p $(@D)
	sed -e 's|@PC_PREFIX@|$(PREFIX)|' -e 's|@PC_LIBDIR@|$(LIBDIR)|' \
		-e 's|@PC_INCLUDEDIR@|$(INCLUDEDIR)|' -e 's|@PC_VERSION@|$(VERSION)|g' \
		-e 's|@PC_LIBM@|-lm|' -e 's|@PC_CFLAGS@||' $< > $@

.PHONY: install uninstall FORCE
FORCE:
install: $(LIB) $(JDOM_LIB) $(B)/jdom_dump $(B)/jstrm.pc $(B)/jdom.pc
	install -d $(DESTDIR)$(LIBDIR)/pkgconfig $(DESTDIR)$(INCLUDEDIR)/jstrm $(DESTDIR)$(BINDIR)
	install -m 644 $(LIB) $(JDOM_LIB) $(DESTDIR)$(LIBDIR)
	install -m 644 $(B)/jstrm.pc $(B)/jdom.pc $(DESTDIR)$(LIBDIR)/pkgconfig
	install -m 644 $(PUBLIC_HEADERS) $(DESTDIR)$(INCLUDEDIR)/jstrm
	install -m 755 $(B)/jdom_dump $(DESTDIR)$(BINDIR)

uninstall:
	rm -f $(DESTDIR)$(LIBDIR)/$(notdir $(LIB)) $(DESTDIR)$(LIBDIR)/$(notdir $(JDOM_LIB))
	rm -f $(DESTDIR)$(LIBDIR)/pkgconfig/jstrm.pc $(DESTDIR)$(LIBDIR)/pkgconfig/jdom.pc
	rm -f $(addprefix $(DESTDIR)$(INCLUDEDIR)/jstrm/,$(PUBLIC_HEADERS))
	-rmdir $(DESTDIR)$(INCLUDEDIR)/jstrm
	rm -f $(DESTDIR)$(BINDIR)/jdom_dump

# the builds (both types); the fuzz corpora in out/fuzz and the locale stay
clean:
	-rm -rf $(OUT)/make
