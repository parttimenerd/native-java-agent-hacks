# Fallback Makefile for hotpatch tests — no CMake, no spdlog (fprintf backend).
# Requires vendored doctest.h in hotpatch/tests/doctest/ (single-header format).
include ../../common.mk

# doctest headers come from the cmake FetchContent tree (run `make -C .. all` once).
DOCTEST_DIR := $(firstword $(wildcard ../build/_deps/doctest-src ../build-jdk24/_deps/doctest-src))

TESTS = hotpatch_standalone_tests

.PHONY: check-doctest test clean
.DEFAULT_GOAL := $(TESTS)

check-doctest:
ifeq ($(DOCTEST_DIR),)
	$(error doctest sources not found — run 'make -C .. all' first to fetch them)
endif

FIXTURES = fixtures/libhotpatch_inline_target.$(LIB_EXT) \
           fixtures/libhotpatch_vtable_target.$(LIB_EXT)

fixtures/libhotpatch_inline_target.$(LIB_EXT): fixtures/inline_target.cpp
	$(CXX) -std=c++17 -O1 -Wall -Wextra $(LIB_FLAGS) $< -o $@

fixtures/libhotpatch_vtable_target.$(LIB_EXT): fixtures/vtable_target.cpp
	$(CXX) -std=c++17 -O1 -Wall -Wextra $(LIB_FLAGS) $< -o $@

hotpatch_standalone_tests: check-doctest $(FIXTURES) \
                            test_platform.cpp test_symbol.cpp test_vtable.cpp \
                            test_inline.cpp test_agent_context.cpp \
                            test_robustness.cpp test_logging.cpp \
                            test_jvmti_glue.cpp
	$(CXX) -std=c++17 -O1 -Wall \
	    -I.. -I../.. -I$(DOCTEST_DIR) -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
	    -DHP_INLINE_FIXTURE_PATH='"$(CURDIR)/fixtures/libhotpatch_inline_target.$(LIB_EXT)"' \
	    -DHP_VTABLE_FIXTURE_PATH='"$(CURDIR)/fixtures/libhotpatch_vtable_target.$(LIB_EXT)"' \
	    $(filter-out check-doctest $(FIXTURES),$^) -o $@
	@echo "Built: $@"

test: hotpatch_standalone_tests
	./hotpatch_standalone_tests --success

clean:
	rm -f hotpatch_standalone_tests $(FIXTURES)
