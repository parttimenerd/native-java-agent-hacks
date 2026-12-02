include ../common.mk

HP_TMP := $(call HP_TMP_ROOT,hello-patch)
TARGET  = libhello_patch.$(LIB_EXT)
DEMO    = vtable_demo

all: $(TARGET) HelloPatch.class $(DEMO)

$(TARGET): hello_patch.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

HelloPatch.class: HelloPatch.java
	javac $(JAVAC_FLAGS) HelloPatch.java

$(DEMO): vtable_demo.cpp
	$(CXX) -std=c++17 -O1 -Wall -o $@ $<
	@echo "Built: $@"

test: $(TARGET) HelloPatch.class
	@echo "=== hello-patch: standalone vtable demo (no JVM required) ==="
	$(CXX) -std=c++17 -O1 -Wall -o $(DEMO) vtable_demo.cpp
	./$(DEMO)
	@echo ""
	@echo "=== hello-patch: G1CollectedHeap::name() InstanceVtablePatch in JVM ==="
	java -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . HelloPatch 2>&1

check: $(TARGET) HelloPatch.class
	@set -o pipefail; out=$$(java \
	    -agentpath:$(CURDIR)/$(TARGET) \
	    -cp . HelloPatch 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'HELLO-PATCH-DONE' \
	  && printf '%s\n' "$$out" | grep -q "heap->name() now returns '\[patched\] G1'" \
	  && printf '%s\n' "$$out" | grep -qE 'hello-patch: reverted after [1-9][0-9]* name\(\) calls' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: hello-patch" \
	  || { printf '%s\n' "$$out"; echo "FAIL: hello-patch"; exit 1; }

clean:
	rm -f $(TARGET) HelloPatch.class $(DEMO) $(HP_TMP).*
