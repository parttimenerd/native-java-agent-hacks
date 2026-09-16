include ../../common.mk

TARGETS = libvmstructs_probe.$(LIB_EXT)

all: $(TARGETS)

libvmstructs_probe.$(LIB_EXT): vmstructs_probe.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

test: libvmstructs_probe.$(LIB_EXT)
	@echo "=== vmstructs-probe: runtime VMStruct enumeration ==="
	@java -agentpath:$(CURDIR)/libvmstructs_probe.$(LIB_EXT)=HeapDump,DCmd,file,path,output,name -version 2>&1 | tee /tmp/vmstructs_probe_out.txt
	@grep -q "vmstructs-probe: matches=" /tmp/vmstructs_probe_out.txt

check: test
	@echo "PASS: vmstructs-probe"

clean:
	rm -f $(TARGETS) /tmp/vmstructs_probe_out.txt /tmp/vmstructs_probe_full.txt