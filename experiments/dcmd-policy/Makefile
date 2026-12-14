include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,dcmd-policy)

TARGETS = $(BUILD_DIR)/libdcmd_policy.$(LIB_EXT) $(BUILD_DIR)/Demo.class

OPTS_MAIN = system_gc=rate-limit:2000,heap_dump=refuse,jfr_start=refuse,thread_dump_to_file=audit
OPTS_JFR = thread_dump=refuse,jfr_start=rate-limit:60000

all: $(TARGETS)

$(BUILD_DIR)/libdcmd_policy.$(LIB_EXT): dcmd_policy.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/Demo.class: Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGETS)
	@echo "=== dcmd-policy scenario main: $(OPTS_MAIN) ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_MAIN) -cp $(BUILD_DIR) Demo main 2>&1
	@echo "=== dcmd-policy scenario jfr: $(OPTS_JFR) ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_JFR) -cp $(BUILD_DIR) Demo jfr 2>&1

check: $(TARGETS)
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_MAIN) -cp $(BUILD_DIR) Demo main > $(HP_TMP).main.out 2>&1 \
	  && java -agentpath:$(CURDIR)/$(BUILD_DIR)/libdcmd_policy.$(LIB_EXT)=$(OPTS_JFR) -cp $(BUILD_DIR) Demo jfr > $(HP_TMP).jfr.out 2>&1 \
	  || { cat $(HP_TMP).main.out $(HP_TMP).jfr.out; echo "FAIL: dcmd-policy (demo exit)"; exit 1; }
	@grep -q "DEMO-PASS" $(HP_TMP).main.out \
	  && grep -q "system_gc=2/1" $(HP_TMP).main.out \
	  && grep -q "DEMO-PASS" $(HP_TMP).jfr.out \
	  && grep -q "jfr_start=1/1" $(HP_TMP).jfr.out \
	  && { rm -f $(HP_TMP).main.out $(HP_TMP).jfr.out; echo "PASS: dcmd-policy"; } \
	  || { cat $(HP_TMP).main.out $(HP_TMP).jfr.out; echo "FAIL: dcmd-policy"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/dcmd-policy-demo.hprof /tmp/dcmd-policy-demo-threads.txt /tmp/dcmd-policy-demo.jfr /tmp/dcmd-policy-demo-rec.jfr /tmp/dcmd-policy-demo-rec2.jfr /tmp/hp-dcmd-policy.*
	rm -f hotspot-pid-*.jfr
