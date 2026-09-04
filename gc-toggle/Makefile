JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE        = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I..
LDFLAGS  = -shared -undefined dynamic_lookup

TARGET = libgc_toggle.dylib

all: $(TARGET) GcToggle.class

$(TARGET): gc_toggle.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

GcToggle.class: GcToggle.java
	javac GcToggle.java

# Quick smoke test: disable GC, allocate until OOM (expected), re-enable and GC
test: $(TARGET) GcToggle.class
	@echo "=== gc-toggle smoke test ==="
	java -Xmx512m -Xms64m \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(PWD)/$(TARGET) \
	     -cp . \
	     GcToggle 2>&1

# Benchmark: disable GC at start, run allocation loop, measure throughput
bench: $(TARGET) GcToggle.class
	@echo "=== gc-toggle benchmark: allocation with GC suppressed ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(PWD)/$(TARGET) \
	     -cp . \
	     GcToggle 2>&1

clean:
	rm -f $(TARGET) GcToggle.class
