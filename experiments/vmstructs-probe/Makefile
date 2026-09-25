include ../../common.mk

# Collision-free scratch prefix for this agent's test outputs
# (see HP_TMP_ROOT in common.mk): concurrent pytest/run_tests.sh runs
# must not share fixed /tmp assertion files.
HP_TMP := $(call HP_TMP_ROOT,vmstructs-probe)

TARGETS = libvmstructs_probe.$(LIB_EXT)

all: $(TARGETS)

libvmstructs_probe.$(LIB_EXT): vmstructs_probe.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

test: libvmstructs_probe.$(LIB_EXT)
	@echo "=== vmstructs-probe: runtime VMStruct enumeration ==="
	@java -agentpath:$(CURDIR)/libvmstructs_probe.$(LIB_EXT)=HeapDump,DCmd,file,path,output,name -version 2>&1 | tee $(HP_TMP).out
	@grep -qE "vmstructs-probe: matches=[1-9][0-9]*" $(HP_TMP).out
	@grep -qE "^VMSTRUCT [A-Za-z0-9_]+::[A-Za-z0-9_]+ offset=[0-9]+" $(HP_TMP).out

check: test
	@echo "PASS: vmstructs-probe"

clean:
	rm -f $(TARGETS) /tmp/vmstructs_probe_out.txt /tmp/vmstructs_probe_full.txt /tmp/hp-vmstructs-probe.*
