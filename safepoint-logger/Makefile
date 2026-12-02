include ../common.mk

TARGET = libsafepoint_logger.$(LIB_EXT)

all: $(TARGET) SafepointLoggerDemo.class

$(TARGET): safepoint_logger.cpp $(HOTPATCH_H)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

SafepointLoggerDemo.class: SafepointLoggerDemo.java
	javac $(JAVAC_FLAGS) SafepointLoggerDemo.java

test: $(TARGET) SafepointLoggerDemo.class
	@echo "=== safepoint-logger test ==="
	java -Xmx128m -Xms32m \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . SafepointLoggerDemo 2>&1

check: $(TARGET) SafepointLoggerDemo.class
	@set -o pipefail; set -e; output=$$(java -Xmx128m -Xms32m \
	     -agentpath:$(CURDIR)/$(TARGET) -cp . SafepointLoggerDemo 2>&1); \
	n=$$(printf '%s\n' "$$output" | grep -c '^\[safepoint\]'); \
	printf '%s\n' "$$output" | grep -q 'SafepointLoggerDemo done' \
	  && printf '%s\n' "$$output" | grep -q 'patches reverted' \
	  && printf '%s\n' "$$output" | grep -qE '\[safepoint\] (G1Collect|SystemGC|ThreadDump|HeapDumper|TryInitiate|G1Pause)' \
	  && printf '%s\n' "$$output" | grep -q '^\[safepoint-summary\] per-op wall-clock pauses' \
	  && printf '%s\n' "$$output" | grep -qE '^\[safepoint-summary\] \S+ +count=[0-9]+ total=[0-9.]+ms max=[0-9.]+ms' \
	  && [ "$$n" -ge 3 ] \
	  && echo "PASS: safepoint-logger ($$n safepoint lines)" \
	  || { printf '%s\n' "$$output"; echo "FAIL: safepoint-logger ($$n safepoint lines)"; exit 1; }

clean:
	rm -f $(TARGET) SafepointLoggerDemo.class
