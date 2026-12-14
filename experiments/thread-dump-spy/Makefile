include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libthread_dump_spy.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/Demo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): thread_dump_spy.cpp $(HOTPATCH_H) slots.h | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(DEMO_CLASS): Demo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) Demo.java

test: $(TARGET) $(DEMO_CLASS)
	@echo "=== thread-dump-spy: concrete-op doit vtable patches ==="
	@set -o pipefail; output=$$(java -agentpath:$(CURDIR)/$(BUILD_DIR)/libthread_dump_spy.$(LIB_EXT) -cp $(BUILD_DIR) Demo 2>&1); \
	rca() { printf '%s\n' "$$output" | grep -Eq "$$1" || { echo "MISS: $$1"; exit 1; }; }; \
	printf '%s\n' "$$output" | head -60; \
	rca 'patched doit\(\) on 3 concrete op classes'; \
	rca 'VM_ThreadDump::doit\(\) #[0-9]+'; \
	rca 'VM_PrintThreads::doit\(\) #[0-9]+'; \
	rca 'VM_FindDeadlocks::doit\(\) #[0-9]+'; \
	rca 'Demo done.'

check: test
	@echo "PASS: thread-dump-spy"

clean:
	rm -rf $(BUILD_DIR)
