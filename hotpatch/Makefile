include ../common.mk

BUILD_DIR := build

# Serialize nested make invocation bodies: pytest `make all` and
# concurrent `make test` runs can race inside BUILD_DIR when the tree is dirty,
# corrupting the link of shared targets.  mkdir is atomic on POSIX and works
# on macOS (no flock(1) there); the trap releases the lock even on failure.
# The wait is BOUNDED (~3 min): if a lock holder is killed mid-recipe the
# directory stays behind — fail loudly with a repair hint instead of hanging
# the whole gate.
# The first mkdir -p keeps the lock reachable on a clean tree (make clean
# removes BUILD_DIR entirely — without it the spin would time out pointlessly).
HP_LOCK = mkdir -p $(BUILD_DIR); \
          _t=0; while ! mkdir $(BUILD_DIR)/.gate.lock 2>/dev/null; do \
            _t=$$((_t+1)); \
            if [ $$_t -gt 360 ]; then \
              echo "hotpatch: stale lock $(BUILD_DIR)/.gate.lock — a previous build was killed; rm -rf it" >&2; \
              exit 1; \
            fi; sleep 0.5; \
          done; \
          trap 'rmdir $(BUILD_DIR)/.gate.lock' EXIT;

.PHONY: all test bench check clean

all: $(BUILD_DIR)/Makefile
	@$(HP_LOCK) $(MAKE) -C $(BUILD_DIR)
	@cp $(BUILD_DIR)/hotpatch_agent_tests.$(LIB_EXT) libhotpatch_test.$(LIB_EXT)
	@cp $(BUILD_DIR)/libhotpatch_bench.$(LIB_EXT)    libhotpatch_bench.$(LIB_EXT) 2>/dev/null || true

$(BUILD_DIR)/Makefile:
	@$(HP_LOCK) cmake -B $(BUILD_DIR) -S . \
	  $(if $(shell xcrun --show-sdk-path 2>/dev/null),-DCMAKE_OSX_SYSROOT=$(shell xcrun --show-sdk-path 2>/dev/null))

# test runs BOTH logging backends: the cmake/ctest suite (HP_USE_SPDLOG) and
# the tests/ Makefile standalone suite (fprintf backend).
test: $(BUILD_DIR)/Makefile
	@$(HP_LOCK) $(MAKE) -C $(BUILD_DIR) && \
	  (cd $(BUILD_DIR) && ctest --output-on-failure) && \
	  echo "=== hotpatch standalone suite (fprintf backend) ===" && \
	  $(MAKE) -C tests test --no-print-directory

bench: $(BUILD_DIR)/Makefile
	@$(HP_LOCK) $(MAKE) -C $(BUILD_DIR) hotpatch_bench
	@echo "--- hotpatch benchmark (with JVM) ---"
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libhotpatch_bench.$(LIB_EXT) -version 2>/dev/null

check: test
	@echo "PASS: hotpatch"

clean:
	rm -rf $(BUILD_DIR)
	rm -f libhotpatch_test.$(LIB_EXT) libhotpatch_bench.$(LIB_EXT)
	rm -f tests/fixtures/libhotpatch_inline_target.$(LIB_EXT) tests/fixtures/libhotpatch_vtable_target.$(LIB_EXT)
