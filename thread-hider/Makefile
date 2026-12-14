include ../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libthread_hider.$(LIB_EXT)

all: $(TARGET) $(BUILD_DIR)/ThreadHider.class

$(TARGET): thread_hider.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/ThreadHider.class: ThreadHider.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) ThreadHider.java

test: $(TARGET) $(BUILD_DIR)/ThreadHider.class
	@echo "=== Thread-hider test ==="
	java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) ThreadHider 2>&1

hide-main: $(TARGET) $(BUILD_DIR)/ThreadHider.class
	@echo "=== Auto-hide main thread via agent option ==="
	java -agentpath:$(CURDIR)/$(TARGET)=main -cp $(BUILD_DIR) ThreadHider 2>&1

check: $(TARGET) $(BUILD_DIR)/ThreadHider.class
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/$(TARGET) -cp $(BUILD_DIR) ThreadHider 2>&1); \
	printf '%s\n' "$$output" | grep -q 'isHidden() = true' \
	  && printf '%s\n' "$$output" | grep -q 'main thread in getAllStackTraces: false' \
	  && printf '%s\n' "$$output" | grep -q 'main thread in getAllStackTraces: true' \
	  && printf '%s\n' "$$output" | grep -q '=== Done ===' \
	  && printf '%s\n' "$$output" | grep -q 'vtable(s) restored' \
	  && echo "PASS: thread-hider" \
	  || { printf '%s\n' "$$output"; echo "FAIL: thread-hider"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f $(TARGET) $(BUILD_DIR)/ThreadHider.class
