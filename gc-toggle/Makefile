include ../common.mk

BUILD_DIR = build
TARGET = $(BUILD_DIR)/libgc_toggle.$(LIB_EXT)
MAIN_CLASS = $(BUILD_DIR)/GcToggle.class
OVERFLOW_CLASS = $(BUILD_DIR)/GcToggleOverflow.class

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

all: $(TARGET) $(MAIN_CLASS) $(OVERFLOW_CLASS)

$(TARGET): gc_toggle.cpp $(HOTPATCH_H) | $(BUILD_DIR)
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

$(MAIN_CLASS): GcToggle.java
	@mkdir -p $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) GcToggle.java

$(OVERFLOW_CLASS): GcToggleOverflow.java $(MAIN_CLASS)
	@mkdir -p $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) GcToggleOverflow.java

test: $(TARGET) $(MAIN_CLASS) $(OVERFLOW_CLASS)
	@echo "=== gc-toggle smoke test ==="
	java -Xmx2g -Xms64m \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) \
	     GcToggle 2>&1
	@echo "=== gc-toggle overflow-fallback test (suppressed GC must still save OOM) ==="
	java -Xmx96m -Xms16m \
	     -agentpath:$(CURDIR)/$(TARGET)=quiet \
	     -cp $(BUILD_DIR) \
	     GcToggleOverflow 2>&1

bench: $(TARGET) $(MAIN_CLASS)
	@echo "=== gc-toggle benchmark: allocation with GC suppressed ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) \
	     GcToggle 2>&1

check: $(TARGET) $(MAIN_CLASS) $(OVERFLOW_CLASS)
	@set -o pipefail; out=$$(java -Xmx2g -Xms64m \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) GcToggle 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'GC attempts suppressed while disabled: [1-9]' \
	  && printf '%s\n' "$$out" | grep -q 'Done. GC ran successfully' \
	  && printf '%s\n' "$$out" | grep -q 'gc-toggle: [1-9][0-9]* patches reverted' \
	  && [ $$rc -eq 0 ] \
	  || { printf '%s\n' "$$out"; echo "FAIL: gc-toggle smoke"; exit 1; }; \
	out2=$$(java -Xmx96m -Xms16m \
	     -agentpath:$(CURDIR)/$(TARGET)=quiet \
	     -cp $(BUILD_DIR) GcToggleOverflow 2>&1); rc2=$$?; \
	printf '%s\n' "$$out2" | grep -qE '^suppressed=[1-9][0-9]* forwarded=[1-9][0-9]* oom=true' \
	  && printf '%s\n' "$$out2" | grep -q 'OVERFLOW-PASS' \
	  && [ $$rc2 -eq 0 ] \
	  && echo "PASS: gc-toggle" \
	  || { printf '%s\n' "$$out2"; echo "FAIL: gc-toggle overflow"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
	rm -f libgc_toggle.$(LIB_EXT) GcToggle.class GcToggleOverflow.class
