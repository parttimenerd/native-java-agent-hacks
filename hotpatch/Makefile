CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -Wall
JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INC  = $(JAVA_HOME)/include
JDK_INC_P= $(JDK_INC)/darwin

all: hotpatch_test libhotpatch_test.dylib

hotpatch_test: hotpatch_test.cpp hotpatch.h slot_descriptors.h
	$(CXX) $(CXXFLAGS) -o $@ hotpatch_test.cpp
	@echo "Built: $@"

# Shared library version so the test binary can be loaded via -agentpath
# (needed for Test 5: slot descriptor verification against live libjvm)
libhotpatch_test.dylib: hotpatch_test.cpp hotpatch.h slot_descriptors.h
	$(CXX) $(CXXFLAGS) -shared -undefined dynamic_lookup \
	    -I$(JDK_INC) -I$(JDK_INC_P) \
	    -DHOTPATCH_TEST_AGENT \
	    -o $@ hotpatch_test.cpp

test: hotpatch_test libhotpatch_test.dylib
	@echo "--- Standalone tests (no JVM) ---"
	./hotpatch_test
	@echo ""
	@echo "--- Slot descriptor tests (with JVM) ---"
	@java -agentpath:$(CURDIR)/libhotpatch_test.dylib -version 2>&1 | tee /tmp/hotpatch_agent_test.out | grep -v "^openjdk\|^OpenJDK\|^Sapmachine\|^SapMachine"; \
	  grep -q "FAILED" /tmp/hotpatch_agent_test.out && { echo "SLOT DESCRIPTOR TESTS FAILED"; exit 1; } || true

check: test
	@echo "PASS: hotpatch"

clean:
	rm -f hotpatch_test libhotpatch_test.dylib
