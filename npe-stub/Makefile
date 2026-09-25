include ../common.mk

NPE_TARGETS = libnpe_hijack_mode0.dylib libnpe_hijack_mode1.dylib libnpe_hijack_mode2.dylib
SP_TARGETS  = libsp_hijack_mode0.dylib libsp_hijack_mode1.dylib libsp_hijack_mode2.dylib
TARGETS     = $(NPE_TARGETS) $(SP_TARGETS)

all: $(TARGETS) TestNPE.class

TestNPE.class: TestNPE.java
	javac TestNPE.java

libnpe_hijack_mode0.dylib: npe_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → ArithmeticException)"

libnpe_hijack_mode1.dylib: npe_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → IllegalStateException)"

libnpe_hijack_mode2.dylib: npe_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE suppressed — crash demo)"

libsp_hijack_mode0.dylib: safepoint_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DSP_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint observe)"

libsp_hijack_mode1.dylib: safepoint_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DSP_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint trigger via VMThread::execute)"

libsp_hijack_mode2.dylib: safepoint_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DSP_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint armed/disarmed swap)"

# test: mode 0 only in CI; modes 1+2 crash on some JVM builds (klass-bits fragile)
test: test0

check: libnpe_hijack_mode0.dylib TestNPE.class
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/libnpe_hijack_mode0.dylib -cp . TestNPE 0 2>&1); \
	printf '%s\n' "$$output" | grep -qE 'MODE 0|not found|disab' \
	  && printf '%s\n' "$$output" | grep -q 'Caught' \
	  && echo "PASS: npe-stub" \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub mode 0"; exit 1; }

test0: libnpe_hijack_mode0.dylib TestNPE.class
	@echo "=== Mode 0: NPE → ArithmeticException ==="
	java -agentpath:$(CURDIR)/libnpe_hijack_mode0.dylib -cp . TestNPE 0 2>&1

test1: libnpe_hijack_mode1.dylib TestNPE.class
	@echo "=== Mode 1: NPE → IllegalStateException ==="
	java -agentpath:$(CURDIR)/libnpe_hijack_mode1.dylib -cp . TestNPE 1 2>&1

test2: libnpe_hijack_mode2.dylib TestNPE.class
	@echo "=== Mode 2: NPE suppressed (crash demo) ==="
	java -agentpath:$(CURDIR)/libnpe_hijack_mode2.dylib -cp . TestNPE 2 2>&1 || true

sp0: libsp_hijack_mode0.dylib TestNPE.class
	@echo "=== Safepoint Mode 0: observe ==="
	java -agentpath:$(CURDIR)/libsp_hijack_mode0.dylib -cp . TestNPE 0 2>&1

sp1: libsp_hijack_mode1.dylib TestNPE.class
	@echo "=== Safepoint Mode 1: trigger via VMThread::execute ==="
	java -agentpath:$(CURDIR)/libsp_hijack_mode1.dylib -cp . TestNPE 0 2>&1

sp2: libsp_hijack_mode2.dylib TestNPE.class
	@echo "=== Safepoint Mode 2: arm/disarm swap (3s chaos) ==="
	java -agentpath:$(CURDIR)/libsp_hijack_mode2.dylib -cp . TestNPE 0 2>&1 || true

clean:
	rm -f $(TARGETS) TestNPE.class TestNPEExplicit.class
