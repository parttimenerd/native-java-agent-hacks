include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix (see HP_TMP_ROOT in common.mk).
HP_TMP := $(call HP_TMP_ROOT,fork-heap-dumper)
OUT := $(HP_TMP).out.txt

LIB = $(BUILD_DIR)/libfork_heap_dumper.$(LIB_EXT)
CLASSES = $(BUILD_DIR)/Demo.class

all: $(LIB) $(CLASSES)

$(LIB): fork_heap_dumper.cpp slots.h $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $< -lz
	@echo "Built: $@"

$(BUILD_DIR)/Demo.class: Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

# Demo.java takes an MXBean dump (live=true), a jcmd -gz=1 -parallel=4 dump
# a jcmd -all dump and a jmap dump with the agent loaded and checks each file (header,
# HEAP_DUMP_END, a marker string, no leftover .part/.p0).  The -all dump is
# then parsed in full by verify_hprof.py.
test: $(LIB) $(CLASSES)
	java -agentpath:$(CURDIR)/$(LIB) -Xmx1g -cp $(BUILD_DIR) Demo 2>&1

check: $(LIB) $(CLASSES)
	@rm -f $(HP_TMP).hprof
	@java -agentpath:$(CURDIR)/$(LIB) -Xmx1g -Ddemo.keep=$(HP_TMP).hprof -cp $(BUILD_DIR) Demo > $(OUT) 2>&1 \
	  || { cat $(OUT); rm -f $(HP_TMP).hprof; echo "FAIL: fork-heap-dumper (demo exit)"; exit 1; }
	@python3 ../heap-dumper-sanitizer/verify_hprof.py $(HP_TMP).hprof >> $(OUT) 2>&1; rm -f $(HP_TMP).hprof
	@grep -q "FORK-DUMP-PASS" $(OUT) \
	  && grep -q "patched VM_HeapDumper::doit" $(OUT) \
	  && [ "$$(grep -c 'fork-heap-dumper: complete path=' $(OUT))" -eq 4 ] \
	  && grep -q "HEAP_DUMP_END at EOF: True" $(OUT) \
	  && cat $(OUT) \
	  && echo "PASS: fork-heap-dumper" \
	  || { cat $(OUT); echo "FAIL: fork-heap-dumper"; exit 1; }
	@rm -f $(OUT)

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all test check clean
