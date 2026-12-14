include ../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libthread_namer.$(LIB_EXT)

all: $(TARGET) $(BUILD_DIR)/ThreadNamer.class

$(TARGET): thread_namer.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/ThreadNamer.class: ThreadNamer.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) ThreadNamer.java

test: $(TARGET) $(BUILD_DIR)/ThreadNamer.class
	@echo "=== thread-namer smoke test ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) ThreadNamer 2>&1); \
	printf '%s\n' "$$output" | head -30; \
	printf '%s\n' "$$output" | grep -q 'patched'; \
	printf '%s\n' "$$output" | grep -E 'restored.*dead-thread'; \
	printf '%s\n' "$$output" | grep -qE 'thread-namer: [0-9]+ instance vtable\(s\) restored' \
	  || { echo 'FAIL: no VMDeath restore marker'; exit 1; }

check: test
	@echo "PASS: thread-namer"

clean:
	rm -rf $(BUILD_DIR)
	rm -f $(TARGET) $(BUILD_DIR)/ThreadNamer.class
