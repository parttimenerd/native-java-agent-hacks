include ../common.mk

NPE_TARGETS = libnpe_hijack_mode0.$(LIB_EXT) libnpe_hijack_mode1.$(LIB_EXT) libnpe_hijack_mode2.$(LIB_EXT)
SP_TARGETS  = libsp_hijack_mode0.$(LIB_EXT) libsp_hijack_mode1.$(LIB_EXT) libsp_hijack_mode2.$(LIB_EXT)
TARGETS     = $(NPE_TARGETS) $(SP_TARGETS)

all: $(TARGETS) TestNPE.class TestNPEEdge.class

TestNPE.class: TestNPE.java
	javac $(JAVAC_FLAGS) TestNPE.java

TestNPEEdge.class: TestNPEEdge.java
	javac $(JAVAC_FLAGS) TestNPEEdge.java

libnpe_hijack_mode0.$(LIB_EXT): npe_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → ArithmeticException)"

libnpe_hijack_mode1.$(LIB_EXT): npe_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → IllegalStateException)"

libnpe_hijack_mode2.$(LIB_EXT): npe_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE suppressed — crash demo)"

libsp_hijack_mode0.$(LIB_EXT): safepoint_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DSP_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint observe)"

libsp_hijack_mode1.$(LIB_EXT): safepoint_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DSP_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint trigger via VMThread::execute)"

libsp_hijack_mode2.$(LIB_EXT): safepoint_hijack.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) -DSP_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint armed/disarmed swap)"

# test: modes 0 and 1 run automatically; mode 2 is a manual crash demo
test: test0 test1

# Check one mode-1 edge scenario: run `TestNPEEdge <case>`, assert the JVM
# survived, and assert on the case-specific output markers (args 2 and 3).
# Argument 3 is optional. Output strings are the test contract — see
# TestNPEEdge.java's class comment.
define CHECK_EDGE =
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp . TestNPEEdge $(1) 2>&1); \
	printf '%s\n' "$$output" | grep -q '$(2)' \
	  $(if $(3),&& printf '%s\n' "$$output" | grep -q '$(3)') \
	  && ! printf '%s\n' "$$output" | grep -q 'A fatal error has been detected' \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub edge $(1)"; exit 1; }
endef

JDK_MAJOR := $(shell java -version 2>&1 | sed -n 's/.*version "\([0-9]*\).*/\1/p')

check: libnpe_hijack_mode0.$(LIB_EXT) libnpe_hijack_mode1.$(LIB_EXT) TestNPE.class TestNPEEdge.class
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/libnpe_hijack_mode0.$(LIB_EXT) -cp . TestNPE 0 2>&1); \
	printf '%s\n' "$$output" | grep -qE 'MODE 0|not found|disab' \
	  && printf '%s\n' "$$output" | grep -q 'Caught' \
	  && echo "PASS: npe-stub" \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub mode 0"; exit 1; }
	@# Mode 1 uses compact object header klass bits (JDK 25+); skip on older JDKs
	@if [ "$(JDK_MAJOR)" -ge 25 ] 2>/dev/null; then \
	  set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp . TestNPE 1 2>&1); \
	  printf '%s\n' "$$output" | grep -q 'Caught IllegalStateException' \
	    && printf '%s\n' "$$output" | grep -q 'TestNPE finished normally' \
	    && ! printf '%s\n' "$$output" | grep -q 'A fatal error has been detected' \
	    && echo "PASS: npe-stub mode 1" \
	    || { printf '%s\n' "$$output"; echo "FAIL: npe-stub mode 1"; exit 1; }; \
	else \
	  echo "SKIP: npe-stub mode 1 (requires JDK 25+ compact object headers, got JDK $(JDK_MAJOR))"; \
	fi
	@if [ "$(JDK_MAJOR)" -ge 25 ] 2>/dev/null; then \
	  $(MAKE) -f $(firstword $(MAKEFILE_LIST)) _check_mode1_edges; \
	else \
	  echo "SKIP: npe-stub mode 1 edges (requires JDK 25+)"; \
	fi
	@echo "PASS: npe-stub"

_check_mode1_edges:
	$(call CHECK_EDGE,subclass,refusing to mutate,OK: subclass kept its type)
	$(call CHECK_EDGE,hash,HASH_PRESERVED)
	$(call CHECK_EDGE,sameframe,NPE_HANDLER caught=java.lang.IllegalStateException)
	@output=$$(java -agentpath:$(CURDIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp . TestNPEEdge escape 2>&1); code=$$?; \
	[ "$$code" -eq 1 ] \
	  && printf '%s\n' "$$output" | grep -q 'Exception in thread "main" java.lang.IllegalStateException' \
	  && ! printf '%s\n' "$$output" | grep -q 'A fatal error has been detected' \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub edge escape (exit $$code)"; exit 1; }
	@echo "PASS: npe-stub mode 1 edges"

test0: libnpe_hijack_mode0.$(LIB_EXT) TestNPE.class
	@echo "=== Mode 0: NPE → ArithmeticException ==="
	java -agentpath:$(CURDIR)/libnpe_hijack_mode0.$(LIB_EXT) -cp . TestNPE 0 2>&1

test1: libnpe_hijack_mode1.$(LIB_EXT) TestNPE.class
	@echo "=== Mode 1: NPE → IllegalStateException ==="
	java -agentpath:$(CURDIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp . TestNPE 1 2>&1

test2: libnpe_hijack_mode2.$(LIB_EXT) TestNPE.class
	@echo "=== Mode 2: NPE suppressed (crash demo) ==="
	java -agentpath:$(CURDIR)/libnpe_hijack_mode2.$(LIB_EXT) -cp . TestNPE 2 2>&1 || true

sp0: libsp_hijack_mode0.$(LIB_EXT) TestNPE.class
	@echo "=== Safepoint Mode 0: observe ==="
	java -agentpath:$(CURDIR)/libsp_hijack_mode0.$(LIB_EXT) -cp . TestNPE 0 2>&1

sp1: libsp_hijack_mode1.$(LIB_EXT) TestNPE.class
	@echo "=== Safepoint Mode 1: trigger via VMThread::execute ==="
	java -agentpath:$(CURDIR)/libsp_hijack_mode1.$(LIB_EXT) -cp . TestNPE 0 2>&1

sp2: libsp_hijack_mode2.$(LIB_EXT) TestNPE.class
	@echo "=== Safepoint Mode 2: arm/disarm swap (3s chaos) ==="
	java -agentpath:$(CURDIR)/libsp_hijack_mode2.$(LIB_EXT) -cp . TestNPE 0 2>&1 || true

clean:
	rm -f $(TARGETS) *.class
