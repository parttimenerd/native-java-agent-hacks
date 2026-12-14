# hello-patch — minimal hp::InstanceVtablePatch agent (G1CollectedHeap::name())
# plus a standalone, JVM-free vtable_demo of the same technique.
include ../common.mk

BUILD_DIR  = build
TARGET     = $(BUILD_DIR)/libhello_patch.$(LIB_EXT)
DEMO       = $(BUILD_DIR)/vtable_demo
MAIN_CLASS = HelloPatch
CLASS      = $(BUILD_DIR)/$(MAIN_CLASS).class
# The agent only patches a G1 heap; pin the collector so small machines (where
# the JVM's default would be Serial) still exercise the patch.
JAVA_RUN   = java -XX:+UseG1GC -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) $(MAIN_CLASS)

.PHONY: all test check clean

all: $(TARGET) $(CLASS) $(DEMO)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): hello_patch.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(CLASS): HelloPatch.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) HelloPatch.java

$(DEMO): vtable_demo.cpp | $(BUILD_DIR)
	$(CXX) -std=c++17 -O1 -Wall -o $@ $<
	@echo "Built: $@"

test: all
	@echo "=== hello-patch: standalone vtable demo (no JVM required) ==="
	./$(DEMO)
	@echo ""
	@echo "=== hello-patch: G1CollectedHeap::name() InstanceVtablePatch in JVM ==="
	$(JAVA_RUN) 2>&1

check: all
	@./$(DEMO) > /dev/null || { ./$(DEMO); echo "FAIL: hello-patch (vtable_demo)"; exit 1; }
	@out=$$($(JAVA_RUN) 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'HELLO-PATCH-DONE' \
	  && printf '%s\n' "$$out" | grep -q "heap->name() now returns '\[patched\] G1'" \
	  && printf '%s\n' "$$out" | grep -qE 'hello-patch: reverted after [1-9][0-9]* name\(\) calls' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: hello-patch" \
	  || { printf '%s\n' "$$out"; echo "FAIL: hello-patch"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f libhello_patch.$(LIB_EXT) HelloPatch.class vtable_demo
