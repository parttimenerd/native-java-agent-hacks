# Fallback Makefile for hotpatch tests — no CMake, no spdlog (fprintf backend).
# Requires vendored doctest.h in hotpatch/tests/doctest/ (single-header format).
include ../../common.mk

TESTS = hotpatch_standalone_tests

hotpatch_standalone_tests: test_platform.cpp test_symbol.cpp test_vtable.cpp \
                            test_inline.cpp test_agent_context.cpp \
                            test_robustness.cpp test_logging.cpp
	$(CXX) -std=c++17 -O1 -Wall \
	    -I.. -I../.. -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
	    $^ -o $@
	@echo "Built: $@"

test: hotpatch_standalone_tests
	./hotpatch_standalone_tests --success

clean:
	rm -f hotpatch_standalone_tests
