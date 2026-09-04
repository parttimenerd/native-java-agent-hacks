JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I..
LDFLAGS  = -shared -undefined dynamic_lookup

NPE_TARGETS = libnpe_hijack_mode0.dylib libnpe_hijack_mode1.dylib libnpe_hijack_mode2.dylib
SP_TARGETS  = libsp_hijack_mode0.dylib libsp_hijack_mode1.dylib libsp_hijack_mode2.dylib
TARGETS     = $(NPE_TARGETS) $(SP_TARGETS)

all: $(TARGETS) TestNPE.class

TestNPE.class: TestNPE.java
	javac TestNPE.java

libnpe_hijack_mode0.dylib: npe_hijack.cpp
	$(CXX) $(CXXFLAGS) -DNPE_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → ArithmeticException)"

libnpe_hijack_mode1.dylib: npe_hijack.cpp
	$(CXX) $(CXXFLAGS) -DNPE_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → IllegalStateException)"

libnpe_hijack_mode2.dylib: npe_hijack.cpp
	$(CXX) $(CXXFLAGS) -DNPE_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE suppressed — crash demo)"

libsp_hijack_mode0.dylib: safepoint_hijack.cpp
	$(CXX) $(CXXFLAGS) -DSP_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint observe)"

libsp_hijack_mode1.dylib: safepoint_hijack.cpp
	$(CXX) $(CXXFLAGS) -DSP_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint trigger via VMThread::execute)"

libsp_hijack_mode2.dylib: safepoint_hijack.cpp
	$(CXX) $(CXXFLAGS) -DSP_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint armed/disarmed swap)"

# Safepoint test targets
sp0: libsp_hijack_mode0.dylib
	@echo "=== Safepoint Mode 0: observe ==="
	java -agentpath:$(PWD)/libsp_hijack_mode0.dylib -cp . TestNPE 0 2>&1

sp1: libsp_hijack_mode1.dylib
	@echo "=== Safepoint Mode 1: trigger via VMThread::execute ==="
	java -agentpath:$(PWD)/libsp_hijack_mode1.dylib -cp . TestNPE 0 2>&1

sp2: libsp_hijack_mode2.dylib
	@echo "=== Safepoint Mode 2: arm/disarm swap (3s chaos) ==="
	java -agentpath:$(PWD)/libsp_hijack_mode2.dylib -cp . TestNPE 0 2>&1 || true

# test: run mode 0 + mode 1 (safe modes); mode 2 is a crash demo, use test2 explicitly
test: test0 test1

clean:
	rm -f $(TARGETS) TestNPE.class TestNPEExplicit.class

# Run mode 0: NPE becomes ArithmeticException
test0: libnpe_hijack_mode0.dylib
	@echo "=== Mode 0: NPE → ArithmeticException ==="
	java -agentpath:$(PWD)/libnpe_hijack_mode0.dylib -cp . TestNPE 0 2>&1

# Run mode 1: NPE becomes IllegalStateException
test1: libnpe_hijack_mode1.dylib
	@echo "=== Mode 1: NPE → IllegalStateException ==="
	java -agentpath:$(PWD)/libnpe_hijack_mode1.dylib -cp . TestNPE 1 2>&1

# Run mode 2: NPE suppressed (will likely crash or corrupt)
test2: libnpe_hijack_mode2.dylib
	@echo "=== Mode 2: NPE suppressed (crash demo) ==="
	java -agentpath:$(PWD)/libnpe_hijack_mode2.dylib -cp . TestNPE 2 2>&1 || true
