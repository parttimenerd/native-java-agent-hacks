include ../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

HP_TMP := $(call HP_TMP_ROOT,interrupt-suppressor)
TARGET  = $(BUILD_DIR)/libinterrupt_suppressor.$(LIB_EXT)

all: $(TARGET) $(BUILD_DIR)/InterruptDemo.class

$(TARGET): interrupt_suppressor.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(BUILD_DIR)/InterruptDemo.class: InterruptDemo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) InterruptDemo.java

test: $(TARGET) $(BUILD_DIR)/InterruptDemo.class
	@echo "=== interrupt-suppressor: Thread.interrupt() Method* surgery demo ==="
	java -Xint \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) InterruptDemo 2>&1

check: $(TARGET) $(BUILD_DIR)/InterruptDemo.class
	@set -o pipefail; out=$$(java -Xint \
	    -agentpath:$(CURDIR)/$(TARGET) \
	    -cp $(BUILD_DIR) InterruptDemo 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'INTERRUPT-SUPPRESSOR-DONE' \
	  && printf '%s\n' "$$out" | grep -q 'interrupt-suppressor: Thread.interrupt() patched' \
	  && printf '%s\n' "$$out" | grep -qE 'interrupt-suppressor: reverted after [1-9][0-9]* interrupt\(\) calls suppressed' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: interrupt-suppressor" \
	  || { printf '%s\n' "$$out"; echo "FAIL: interrupt-suppressor"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f $(TARGET) $(BUILD_DIR)/InterruptDemo.class $(HP_TMP).*
