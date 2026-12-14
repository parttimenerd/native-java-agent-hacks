include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libosr_detector.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/OsrDemo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): osr_detector.cpp slots.h $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ osr_detector.cpp
	@echo "Built: $@"

$(DEMO_CLASS): OsrDemo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) OsrDemo.java

test: $(TARGET) $(DEMO_CLASS)
	@echo "=== osr-detector smoke test ==="
	java -XX:+TieredCompilation \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) OsrDemo 2>&1

check: $(TARGET) $(DEMO_CLASS)
	@set -o pipefail; out=$$(java -XX:+TieredCompilation \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) OsrDemo 2>&1); rc=$$?; \
	printf '%s\n' "$$out" | grep -q 'osr-detector: patched Compiler::compile_method (C1)' \
	  && printf '%s\n' "$$out" | grep -qE '\[osr-detector\] [1-9][0-9]* OSR compilations' \
	  && printf '%s\n' "$$out" | grep -qE 'OSR bci=[0-9]+  C[12]  \S+::\S+' \
	  && printf '%s\n' "$$out" | grep -q 'osr-detector: patches reverted' \
	  && printf '%s\n' "$$out" | grep -q 'OsrDemo done' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: osr-detector" \
	  || { printf '%s\n' "$$out"; echo "FAIL: osr-detector"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)
