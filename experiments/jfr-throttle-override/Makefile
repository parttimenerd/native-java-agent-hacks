include ../../common.mk

TARGETS = libjfr_throttle_override.$(LIB_EXT)

all: $(TARGETS) Demo.class

libjfr_throttle_override.$(LIB_EXT): jfr_throttle_override.cpp $(HOTPATCH_H) slots.h
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac $(JAVAC_FLAGS) Demo.java

test: libjfr_throttle_override.$(LIB_EXT) Demo.class
	@echo "=== jfr-throttle-override: JfrEventThrottler::next_window_params vtable patch ==="
	@set -o pipefail; set -e; output=$$(java -agentpath:$(CURDIR)/libjfr_throttle_override.$(LIB_EXT) -cp . Demo 2>&1); \
	printf '%s\n' "$$output" | head -50; \
	printf '%s\n' "$$output" | grep -q 'JfrEventThrottler::next_window_params'; \
	printf '%s\n' "$$output" | grep -Eq '[0-9]+ window boundaries intercepted; patch reverted'; \
	printf '%s\n' "$$output" | grep -q 'Demo done.'

check: test
	@echo "PASS: jfr-throttle-override"

clean:
	rm -f $(TARGETS) Demo.class *.jfr
