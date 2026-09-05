include ../common.mk

TARGET = libgc_toggle.dylib

all: $(TARGET) GcToggle.class

$(TARGET): gc_toggle.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

GcToggle.class: GcToggle.java
	javac GcToggle.java

test: $(TARGET) GcToggle.class
	@echo "=== gc-toggle smoke test ==="
	java -Xmx512m -Xms64m \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . \
	     GcToggle 2>&1

bench: $(TARGET) GcToggle.class
	@echo "=== gc-toggle benchmark: allocation with GC suppressed ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(CURDIR)/$(TARGET) \
	     -cp . \
	     GcToggle 2>&1

check: test
	@echo "PASS: gc-toggle"

clean:
	rm -f $(TARGET) GcToggle.class
