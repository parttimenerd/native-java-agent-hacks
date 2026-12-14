include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,vmstructs-probe)

TARGETS = $(BUILD_DIR)/libvmstructs_probe.$(LIB_EXT)

all: $(TARGETS)

$(BUILD_DIR)/libvmstructs_probe.$(LIB_EXT): vmstructs_probe.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

test: $(BUILD_DIR)/libvmstructs_probe.$(LIB_EXT)
	@echo "=== vmstructs-probe: runtime VMStruct enumeration ==="
	@java -agentpath:$(CURDIR)/$(BUILD_DIR)/libvmstructs_probe.$(LIB_EXT)=HeapDump,DCmd,file,path,output,name -version 2>&1 | tee $(HP_TMP).out
	@grep -qE "vmstructs-probe: matches=[1-9][0-9]*" $(HP_TMP).out \
	  || { rm -f $(HP_TMP).out; echo "FAIL: vmstructs-probe"; exit 1; }
	@grep -qE "^VMSTRUCT [A-Za-z0-9_]+::[A-Za-z0-9_]+ offset=[0-9]+" $(HP_TMP).out \
	  || { rm -f $(HP_TMP).out; echo "FAIL: vmstructs-probe"; exit 1; }
	@rm -f $(HP_TMP).out

check: test
	@echo "PASS: vmstructs-probe"

clean:
	rm -rf $(BUILD_DIR)
	rm -f /tmp/hp-vmstructs-probe.*
