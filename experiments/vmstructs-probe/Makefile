include ../../common.mk

TARGETS = libvmstructs_probe.dylib

all: $(TARGETS)

libvmstructs_probe.dylib: vmstructs_probe.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

test: libvmstructs_probe.dylib
	@echo "=== vmstructs-probe: runtime VMStruct enumeration ==="
	@java -agentpath:$(CURDIR)/libvmstructs_probe.dylib=HeapDump,DCmd,file,path,output,name -version 2>&1 | tee /tmp/vmstructs_probe_out.txt
	@grep -q "vmstructs-probe: matches=" /tmp/vmstructs_probe_out.txt

check: test
	@echo "PASS: vmstructs-probe"

clean:
	rm -f $(TARGETS) /tmp/vmstructs_probe_out.txt /tmp/vmstructs_probe_full.txt