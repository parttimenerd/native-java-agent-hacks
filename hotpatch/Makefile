include ../common.mk

all: hotpatch_test libhotpatch_test.$(LIB_EXT) libhotpatch_bench.$(LIB_EXT)

hotpatch_test: hotpatch_test.cpp hotpatch.h slot_descriptors.h
	$(CXX) -std=c++17 -O1 -Wall -I.. -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) -o $@ hotpatch_test.cpp
	@echo "Built: $@"

libhotpatch_test.$(LIB_EXT): hotpatch_test.cpp hotpatch.h slot_descriptors.h
	$(CXX) -std=c++17 -O1 -Wall $(LIB_FLAGS) \
	    -I.. -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
	    -DHOTPATCH_TEST_AGENT \
	    -o $@ hotpatch_test.cpp

libhotpatch_bench.$(LIB_EXT): hotpatch_bench.cpp hotpatch.h slot_descriptors.h
	$(CXX) -std=c++17 -O2 -Wall $(LIB_FLAGS) \
	    -I.. -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
	    -o $@ hotpatch_bench.cpp
	@echo "Built: $@"

test: hotpatch_test libhotpatch_test.$(LIB_EXT)
	@echo "--- Standalone tests (no JVM) ---"
	./hotpatch_test
	@echo ""
	@echo "--- Slot descriptor tests (with JVM) ---"
	@java -agentpath:$(CURDIR)/libhotpatch_test.$(LIB_EXT) -version \
	    > /tmp/hotpatch_agent_test.out 2>&1; \
	  java_exit=$$?; \
	  cat /tmp/hotpatch_agent_test.out | grep -v "^openjdk\|^OpenJDK\|^Sapmachine\|^SapMachine"; \
	  if [ $$java_exit -ne 0 ] || grep -q "\[FAIL\]" /tmp/hotpatch_agent_test.out; then \
	    echo "SLOT DESCRIPTOR TESTS FAILED (java exit=$$java_exit)"; exit 1; \
	  fi

bench: libhotpatch_bench.$(LIB_EXT)
	@echo "--- hotpatch benchmark (with JVM) ---"
	@java -agentpath:$(CURDIR)/libhotpatch_bench.$(LIB_EXT) -version 2>/dev/null

check: test
	@echo "PASS: hotpatch"

clean:
	rm -f hotpatch_test libhotpatch_test.$(LIB_EXT) libhotpatch_bench.$(LIB_EXT)
