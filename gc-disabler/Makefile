JAVA_HOME ?= $(shell java -XshowSettings:all -version 2>&1 | grep 'java.home' | awk '{print $$3}')
JDK_INCLUDE        = $(JAVA_HOME)/include
JDK_INCLUDE_PLATFORM = $(JDK_INCLUDE)/darwin

CXX      = clang++
CXXFLAGS = -std=c++17 -O1 -fPIC -Wall \
           -I$(JDK_INCLUDE) -I$(JDK_INCLUDE_PLATFORM) \
           -I..
LDFLAGS  = -shared -undefined dynamic_lookup

TARGET = libgc_disabler.dylib

all: $(TARGET)

$(TARGET): gc_disabler.cpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $<
	@echo "Built: $@"

# Quick smoke test: allocate 100M objects, should see no GC pauses
test: $(TARGET)
	@echo "=== Smoke test: allocation loop, no GC pauses expected ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(PWD)/$(TARGET) \
	     -cp . \
	     AllocTest 2>&1

# Download renaissance if not present, then run
RENAISSANCE_JAR ?= renaissance-gpl-0.16.0.jar
$(RENAISSANCE_JAR):
	curl -L -o $@ https://github.com/renaissance-benchmarks/renaissance/releases/download/v0.16.0/renaissance-gpl-0.16.0.jar

renaissance: $(TARGET) $(RENAISSANCE_JAR)
	@echo "=== Renaissance: finagle-http (allocation-heavy) ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(PWD)/$(TARGET) \
	     -jar $(RENAISSANCE_JAR) finagle-http 2>&1

renaissance-all: $(TARGET) $(RENAISSANCE_JAR)
	@echo "=== Renaissance: all benchmarks ==="
	java -Xmx14g -Xms1g \
	     -Xlog:gc*:stdout:time \
	     -agentpath:$(PWD)/$(TARGET) \
	     -jar $(RENAISSANCE_JAR) all 2>&1

clean:
	rm -f $(TARGET)
