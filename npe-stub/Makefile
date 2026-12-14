include ../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

NPE_TARGETS = $(BUILD_DIR)/libnpe_hijack_mode0.$(LIB_EXT) $(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT) $(BUILD_DIR)/libnpe_hijack_mode2.$(LIB_EXT)
SP_TARGETS  = $(BUILD_DIR)/libsp_hijack_mode0.$(LIB_EXT) $(BUILD_DIR)/libsp_hijack_mode1.$(LIB_EXT) $(BUILD_DIR)/libsp_hijack_mode2.$(LIB_EXT)
TARGETS     = $(NPE_TARGETS) $(SP_TARGETS)

CLASSES     = $(BUILD_DIR)/TestNPE.class $(BUILD_DIR)/TestNPEEdge.class $(BUILD_DIR)/TestNPEExplicit.class

all: $(TARGETS) $(CLASSES)

$(BUILD_DIR)/TestNPE.class: TestNPE.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) TestNPE.java

$(BUILD_DIR)/TestNPEEdge.class: TestNPEEdge.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) TestNPEEdge.java

$(BUILD_DIR)/TestNPEExplicit.class: TestNPEExplicit.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) TestNPEExplicit.java

$(BUILD_DIR)/libnpe_hijack_mode0.$(LIB_EXT): npe_hijack.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → ArithmeticException)"

$(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT): npe_hijack.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE → IllegalStateException)"

$(BUILD_DIR)/libnpe_hijack_mode2.$(LIB_EXT): npe_hijack.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -DNPE_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (NPE suppressed — crash demo)"

$(BUILD_DIR)/libsp_hijack_mode0.$(LIB_EXT): safepoint_hijack.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -DSP_MODE=0 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint observe)"

$(BUILD_DIR)/libsp_hijack_mode1.$(LIB_EXT): safepoint_hijack.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -DSP_MODE=1 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint trigger via VMThread::execute)"

$(BUILD_DIR)/libsp_hijack_mode2.$(LIB_EXT): safepoint_hijack.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -DSP_MODE=2 $(LDFLAGS) -o $@ $<
	@echo "Built: $@ (safepoint armed/disarmed swap)"

# test: modes 0 and 1 run automatically; mode 2 is a manual crash demo
test: test0 test1

# Check one mode-1 edge scenario: run `TestNPEEdge <case>`, assert the JVM
# survived, and assert on the case-specific output markers (args 2 and 3).
# Argument 3 is optional. Output strings are the test contract — see
# TestNPEEdge.java's class comment.
define CHECK_EDGE =
	@set -o pipefail; set -e; output=$$(java $(COH) -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp $(BUILD_DIR) TestNPEEdge $(1) 2>&1); \
	printf '%s\n' "$$output" | grep -q '$(2)' \
	  $(if $(3),&& printf '%s\n' "$$output" | grep -q '$(3)') \
	  && ! printf '%s\n' "$$output" | grep -q 'A fatal error has been detected' \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub edge $(1)"; exit 1; }
endef

# Mode 1 needs compact object headers (narrowKlass in the markWord): default on
# JDK 26+, opt-in on JDK 25.
COH := -XX:+UseCompactObjectHeaders
JDK_MAJOR := $(shell java -version 2>&1 | sed -n 's/.*version "\([0-9]*\).*/\1/p')

check: $(BUILD_DIR)/libnpe_hijack_mode0.$(LIB_EXT) $(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT) $(SP_TARGETS) $(CLASSES)
	@# Mode 0 is interpreter-only: under -Xint the null-receiver field access
	@# must translate to ArithmeticException via the stub-pointer swap.
	@set -o pipefail; set -e; output=$$(java -Xint -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode0.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 0 2>&1); \
	printf '%s\n' "$$output" | grep -q 'MODE 0 installed' \
	  && printf '%s\n' "$$output" | grep -q 'Caught ArithmeticException' \
	  && ! printf '%s\n' "$$output" | grep -q 'A fatal error has been detected' \
	  && echo "PASS: npe-stub mode 0" \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub mode 0"; exit 1; }
	@# Mode 1 uses compact object header klass bits (JDK 25+); skip on older JDKs
	@if [ "$(JDK_MAJOR)" -ge 25 ] 2>/dev/null; then \
	  set -o pipefail; set -e; output=$$(java $(COH) -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 1 2>&1); \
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
	@# Mode 0 scope: only faulting NPEs are translated; a real `throw new NPE`
	@# never reaches the stub (see TestNPEExplicit.java).
	@output=$$(java -Xint -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode0.$(LIB_EXT) -cp $(BUILD_DIR) TestNPEExplicit 2>&1); \
	printf '%s\n' "$$output" | grep -q '^getfield: java.lang.ArithmeticException' \
	  && printf '%s\n' "$$output" | grep -q '^explicit: java.lang.NullPointerException' \
	  && printf '%s\n' "$$output" | grep -q '^divzero: java.lang.ArithmeticException' \
	  && echo "PASS: npe-stub mode 0 scope" \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub mode 0 scope"; exit 1; }
	@$(MAKE) --no-print-directory -f $(firstword $(MAKEFILE_LIST)) _check_safepoint
	@echo "PASS: npe-stub"

# Safepoint companion: each mode must show its effect, keep the app running and
# exit 0; mode 2 must also restore the swapped poll values.
#   sp0: symbols resolve and _state is readable (observation only)
#   sp1: our doit() runs while _state == _synchronized (a real safepoint)
#   sp2: poll values are swapped, then restored
_check_safepoint:
	@for m in 0 1 2; do \
	  case $$m in \
	    0) a='MODE 0 — observation only'; b='= 0 (_not_synchronized)';; \
	    1) a='SafepointSynchronize::_state = 2 (_synchronized)'; b='VMThread::execute returned';; \
	    2) a='swap complete — safepoint polling inverted'; b='MODE 2 — poll values restored';; \
	  esac; \
	  output=$$(java -agentpath:$(CURDIR)/$(BUILD_DIR)/libsp_hijack_mode$$m.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 0 2>&1); code=$$?; \
	  [ "$$code" -eq 0 ] \
	    && printf '%s\n' "$$output" | grep -qF "$$a" \
	    && printf '%s\n' "$$output" | grep -qF "$$b" \
	    && printf '%s\n' "$$output" | grep -q 'TestNPE finished normally' \
	    && ! printf '%s\n' "$$output" | grep -q 'A fatal error has been detected' \
	    && echo "PASS: npe-stub sp$$m" \
	    || { printf '%s\n' "$$output"; echo "FAIL: npe-stub sp$$m (exit $$code)"; exit 1; }; \
	done

_check_mode1_edges:
	$(call CHECK_EDGE,subclass,refusing to mutate,OK: subclass kept its type)
	$(call CHECK_EDGE,hash,HASH_PRESERVED)
	$(call CHECK_EDGE,sameframe,NPE_HANDLER caught=java.lang.IllegalStateException)
	@output=$$(java $(COH) -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp $(BUILD_DIR) TestNPEEdge escape 2>&1); code=$$?; \
	[ "$$code" -eq 1 ] \
	  && printf '%s\n' "$$output" | grep -q 'Exception in thread "main" java.lang.IllegalStateException' \
	  && ! printf '%s\n' "$$output" | grep -q 'A fatal error has been detected' \
	  || { printf '%s\n' "$$output"; echo "FAIL: npe-stub edge escape (exit $$code)"; exit 1; }
	@echo "PASS: npe-stub mode 1 edges"

test0: $(BUILD_DIR)/libnpe_hijack_mode0.$(LIB_EXT) $(BUILD_DIR)/TestNPE.class
	@echo "=== Mode 0: NPE → ArithmeticException (interpreter-only, -Xint) ==="
	java -Xint -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode0.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 0 2>&1

test1: $(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT) $(BUILD_DIR)/TestNPE.class
	@echo "=== Mode 1: NPE → IllegalStateException ==="
	java $(COH) -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode1.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 1 2>&1

test2: $(BUILD_DIR)/libnpe_hijack_mode2.$(LIB_EXT) $(BUILD_DIR)/TestNPE.class
	@echo "=== Mode 2: NPE suppressed (crash demo) ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libnpe_hijack_mode2.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 2 2>&1 || true

sp0: $(BUILD_DIR)/libsp_hijack_mode0.$(LIB_EXT) $(BUILD_DIR)/TestNPE.class
	@echo "=== Safepoint Mode 0: observe ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libsp_hijack_mode0.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 0 2>&1

sp1: $(BUILD_DIR)/libsp_hijack_mode1.$(LIB_EXT) $(BUILD_DIR)/TestNPE.class
	@echo "=== Safepoint Mode 1: trigger via VMThread::execute ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libsp_hijack_mode1.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 0 2>&1

sp2: $(BUILD_DIR)/libsp_hijack_mode2.$(LIB_EXT) $(BUILD_DIR)/TestNPE.class
	@echo "=== Safepoint Mode 2: arm/disarm swap (3s chaos) ==="
	java -agentpath:$(CURDIR)/$(BUILD_DIR)/libsp_hijack_mode2.$(LIB_EXT) -cp $(BUILD_DIR) TestNPE 0 2>&1 || true

clean:
	rm -rf $(BUILD_DIR)
	rm -f $(TARGETS) *.class
