include ../../common.mk

TARGETS = libjfr_throttle_override.$(LIB_EXT)

all: $(TARGETS) Demo.class

libjfr_throttle_override.$(LIB_EXT): jfr_throttle_override.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

Demo.class: Demo.java
	javac Demo.java

test: libjfr_throttle_override.$(LIB_EXT) Demo.class
	@echo "=== jfr-throttle-override: JfrEventThrottler::next_window_params vtable patch ==="
	java -agentpath:$(CURDIR)/libjfr_throttle_override.$(LIB_EXT) \
	     -cp . Demo 2>&1

check: test
	@echo "PASS: jfr-throttle-override"

clean:
	rm -f $(TARGETS) Demo.class *.jfr
