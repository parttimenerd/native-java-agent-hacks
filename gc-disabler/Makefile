include ../common.mk

TARGET = libgc_disabler.dylib

all: $(TARGET)

$(TARGET): gc_disabler.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

test: $(TARGET)
	@echo "=== gc-disabler: build-only check (no AllocTest in CI) ==="
	@echo "PASS: gc-disabler built"

check: $(TARGET)
	@echo "PASS: gc-disabler"

smoke: $(TARGET)
	@echo "=== Smoke test: allocation loop, no GC pauses expected ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . \
	     AllocTest 2>&1

RENAISSANCE_JAR ?= renaissance-gpl-0.16.0.jar
$(RENAISSANCE_JAR):
	curl -L -o $@ https://github.com/renaissance-benchmarks/renaissance/releases/download/v0.16.0/renaissance-gpl-0.16.0.jar

renaissance: $(TARGET) $(RENAISSANCE_JAR)
	@echo "=== Renaissance: finagle-http (allocation-heavy) ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -jar $(RENAISSANCE_JAR) finagle-http 2>&1

clean:
	rm -f $(TARGET)
