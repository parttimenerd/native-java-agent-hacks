include ../common.mk

BUILD_DIR := build

.PHONY: all test bench check clean

all: $(BUILD_DIR)/Makefile
	$(MAKE) -C $(BUILD_DIR)
	@cp $(BUILD_DIR)/hotpatch_agent_tests.$(LIB_EXT) libhotpatch_test.$(LIB_EXT)
	@cp $(BUILD_DIR)/libhotpatch_bench.$(LIB_EXT)    libhotpatch_bench.$(LIB_EXT) 2>/dev/null || true

$(BUILD_DIR)/Makefile:
	cmake -B $(BUILD_DIR) -S .

test: $(BUILD_DIR)/Makefile
	$(MAKE) -C $(BUILD_DIR)
	cd $(BUILD_DIR) && ctest --output-on-failure

bench: $(BUILD_DIR)/Makefile
	$(MAKE) -C $(BUILD_DIR) hotpatch_bench
	@echo "--- hotpatch benchmark (with JVM) ---"
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libhotpatch_bench.$(LIB_EXT) -version 2>/dev/null

check: test
	@echo "PASS: hotpatch"

clean:
	rm -rf $(BUILD_DIR)
