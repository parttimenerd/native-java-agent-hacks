include ../../common.mk

BUILD_DIR = build

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

TARGET = $(BUILD_DIR)/libhandshake_watch.$(LIB_EXT)
DEMO_CLASS = $(BUILD_DIR)/HandshakeDemo.class

all: $(TARGET) $(DEMO_CLASS)

$(TARGET): handshake_watch.cpp slots.h $(HOTPATCH_H) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ handshake_watch.cpp
	@echo "Built: $@"

$(DEMO_CLASS): HandshakeDemo.java | $(BUILD_DIR)
	javac $(JAVAC_FLAGS) -d $(BUILD_DIR) HandshakeDemo.java

test: check

# HandshakeDemo forces one deoptimization handshake (class-hierarchy change),
# so at least one all-threads handshake must be counted — no JFR needed.
check: $(TARGET) $(DEMO_CLASS)
	@set -o pipefail; out=$$(java -agentpath:$(CURDIR)/$(TARGET) \
	     -cp $(BUILD_DIR) HandshakeDemo 2>&1); rc=$$?; \
	printf '%s\n' "$$out"; \
	printf '%s\n' "$$out" | grep -q 'handshake-watch: patched VM_HandshakeAllThreads::doit' \
	  && printf '%s\n' "$$out" | grep -qE '\[handshake-watch\] [1-9][0-9]* all-threads handshakes' \
	  && printf '%s\n' "$$out" | grep -q 'handshake-watch: patches reverted' \
	  && printf '%s\n' "$$out" | grep -q 'HandshakeDemo done' \
	  && [ $$rc -eq 0 ] \
	  && echo "PASS: handshake-watch" \
	  || { echo "FAIL: handshake-watch"; exit 1; }

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all test check clean
